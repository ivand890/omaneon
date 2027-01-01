#include "smbusenumerator.h"
#include "i2cdevbus.h"
#include "pluginhost.h"
#include "devicemanager.h"
#include "compositeenumerator.h"
#include "daemon.h"
#include "daemonclient.h"
#include "hostconfig.h"
#include "virtualtransport.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QSignalSpy>
#include <QScopeGuard>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QtTest>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
#include <mutex>
#include <thread>

namespace {
bool put(const QString &path, const QByteArray &bytes)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

struct Transaction {
    int kind;
    int address;
    int command;
    int value;
    QByteArray bytes;
    Qt::HANDLE thread;
    std::chrono::steady_clock::time_point time = std::chrono::steady_clock::now();
};

class FakeSmbusBus final : public SmbusBus
{
public:
    mutable std::mutex mutex;
    QList<Transaction> log;
    std::deque<SmbusResult> replies;
    std::atomic<int> active{0};
    std::atomic<bool> overlap{false};
    int delayUs = 0;
    std::function<void(const Transaction &)> onTransaction;

    QList<Transaction> transactions() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return log;
    }

    SmbusResult transact(int kind, int address, int command, int value = 0, const QByteArray &bytes = {})
    {
        if (active.fetch_add(1) != 0) {
            overlap = true;
        }
        if (delayUs) {
            QThread::usleep(delayUs);
        }
        SmbusResult result{true, 0x42, {}};
        {
            std::lock_guard<std::mutex> lock(mutex);
            log.append({kind, address, command, value, bytes, QThread::currentThreadId()});
            if (!replies.empty()) {
                result = replies.front();
                replies.pop_front();
            }
        }
        if (onTransaction) {
            onTransaction({kind, address, command, value, bytes, QThread::currentThreadId()});
        }
        --active;
        return result;
    }

    SmbusResult readByteData(int address, int command) override
    {
        return transact(0, address, command);
    }

    SmbusResult writeByteData(int address, int command, int value) override
    {
        return transact(1, address, command, value);
    }

    SmbusResult writeWordData(int address, int command, int word) override
    {
        return transact(2, address, command, word);
    }

    SmbusResult writeBlockData(int address, int command, const QByteArray &bytes) override
    {
        return transact(3, address, command, 0, bytes);
    }
};

struct Tree {
    QTemporaryDir temp;
    QString sys = temp.filePath("sys");
    QString dev = temp.filePath("dev");
    std::shared_ptr<FakeSmbusBus> bus = std::make_shared<FakeSmbusBus>();
    std::atomic<int> opens{0};

    Tree()
    {
        QDir().mkpath(sys + "/bus/i2c/devices");
        QDir().mkpath(dev);
    }

    bool adapter(const QString &pci, int number, const QByteArray &name,
                 const QByteArray &klass = "0x030000", const QByteArray &vendor = "0x10de")
    {
        const QString parent = sys + "/devices/" + pci;
        for (const auto &pair : {qMakePair("vendor", vendor), qMakePair("device", QByteArray("0x2504")),
                                qMakePair("subsystem_vendor", QByteArray("0x1043")),
                                qMakePair("subsystem_device", QByteArray("0x87f3")),
                                qMakePair("class", klass)}) {
            if (!put(parent + '/' + pair.first, pair.second)) {
                return false;
            }
        }
        const QString path = parent + "/i2c-" + QString::number(number);
        return put(path + "/name", name)
            && QFile::link(path, sys + "/bus/i2c/devices/i2c-" + QString::number(number));
    }

    SmbusEnumerator::BusFactory factory()
    {
        return [this](const QString &node) -> std::shared_ptr<SmbusBus> {
            if (!node.startsWith(dev + '/')) {
                qFatal("Test tried to use a node outside its temporary dev root");
            }
            ++opens;
            return bus;
        };
    }

    bool gpu()
    {
        return adapter("0000:01:00.0", 4, "NVIDIA i2c adapter 0 at 1:00.0");
    }
};

QString source(const QString &probe = "return bus.readByteData(0xa0) === 0x42;",
               const QString &initialize = {}, const QString &render = {}, const QString &shutdown = {},
               const QString &match = "return adapter.pciVendor === 0x10de;",
               const QString &addresses = "[0x67]", const QString &top = {})
{
    return QString(R"JS(
// Source: original fictional test protocol; no hardware protocol.
%1
export function Name() { return 'Fictional light'; }
export function Type() { return 'smbus'; }
export function Addresses() { return %2; }
export function MatchAdapter(adapter) { %3 }
export function Probe(bus) { %4 }
export function Size() { return [1, 1]; }
export function LedNames() { return ['Light']; }
export function LedPositions() { return [[0, 0]]; }
export function Initialize() { %5 }
export function Render() { %6 }
export function Shutdown() { %7 }
)JS").arg(top, addresses, match, probe, initialize, render, shutdown);
}

QString plugin(Tree &tree, const QString &text, const QString &name = "test.js")
{
    const QString path = tree.temp.filePath("plugins/" + name);
    return put(path, text.toUtf8()) ? path : QString();
}

std::shared_ptr<SmbusAdapter> adapter(const std::shared_ptr<FakeSmbusBus> &bus)
{
    auto shared = std::make_shared<SmbusAdapter>();
    shared->bus = bus;
    return shared;
}

// The TLS destructor runs after QThread::finished. A replacement must wait for it too.
struct SessionExit {
    std::shared_ptr<std::atomic<bool>> ended;
    ~SessionExit()
    {
        QThread::msleep(40);
        *ended = true;
    }
};

// A short retry can finish between two QTRY polls. Record the actual transition
// on the manager thread so the tests can also measure the backoff from that point.
struct FailureLog : QObject {
    QList<std::chrono::steady_clock::time_point> times;
    QString error;
    bool failed = false;

    FailureLog(DeviceManager &manager, const QString &id)
    {
        connect(&manager, &DeviceManager::changed, this, [this, &manager, id] {
            for (const auto &entry : manager.devices()) {
                const auto device = entry.toObject();
                if (device.value("id") == id) {
                    const bool nowFailed = device.value("state") == "failed";
                    if (nowFailed && !failed) {
                        times.append(std::chrono::steady_clock::now());
                        error = device.value("error").toString();
                    }
                    failed = nowFailed;
                    return;
                }
            }
        });
    }
};

struct SessionTrace {
    std::mutex mutex;
    QList<QPair<int, int>> log;
    std::shared_ptr<std::atomic<bool>> lastExit;
    std::atomic<bool> overlappingOwners{false};
    std::atomic<bool> useAfterInvalidate{false};
    std::atomic<int> invalidatedThrough{0};
    std::atomic<int> probes{0};
    std::atomic<int> shutdownStarted{0};
    std::atomic<int> shutdownEnded{0};

    void record(int generation, const Transaction &transaction)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (generation <= invalidatedThrough) {
            useAfterInvalidate = true;
        }
        if (transaction.command == 0xa0) {
            if (lastExit && !lastExit->load()) {
                overlappingOwners = true;
            }
            lastExit = std::make_shared<std::atomic<bool>>(false);
            thread_local std::unique_ptr<SessionExit> exit;
            exit = std::make_unique<SessionExit>();
            exit->ended = lastExit;
            ++probes;
        }
        if (transaction.command == 0xf0) {
            ++shutdownStarted;
        }
        if (transaction.command == 0xf1) {
            ++shutdownEnded;
        }
        log.append({generation, transaction.command});
    }

    QList<QPair<int, int>> transactions()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return log;
    }
};

class GenerationBuses
{
public:
    std::shared_ptr<SessionTrace> trace = std::make_shared<SessionTrace>();
    std::atomic<int> opens{0};
    QList<QString> nodes;
    QList<std::weak_ptr<FakeSmbusBus>> buses;
    std::mutex mutex;

    SmbusEnumerator::BusFactory factory(Tree &tree)
    {
        const auto dev = tree.dev;
        return [this, dev](const QString &node) -> std::shared_ptr<SmbusBus> {
            if (!node.startsWith(dev + '/')) {
                qFatal("Test backend outside temporary dev root");
            }
            const int generation = ++opens;
            auto bus = std::make_shared<FakeSmbusBus>();
            bus->onTransaction = [trace = trace, generation](const Transaction &transaction) {
                trace->record(generation, transaction);
            };
            std::lock_guard<std::mutex> lock(mutex);
            nodes.append(node);
            buses.append(bus);
            return bus;
        };
    }
};

constexpr unsigned long functions = I2C_FUNC_SMBUS_READ_BYTE_DATA | I2C_FUNC_SMBUS_WRITE_BYTE_DATA
    | I2C_FUNC_SMBUS_WRITE_WORD_DATA | I2C_FUNC_SMBUS_WRITE_BLOCK_DATA;

struct Ioctls {
    unsigned long mask = functions;
    unsigned long errorRequest = 0;
    int code = 0;
    int interrupted = 0;
    int opens = 0;
    int closes = 0;
    QList<unsigned long> requests;
    QList<int> addresses;
    QList<Transaction> transfers;

    I2cDevBus::SystemCalls calls()
    {
        return {
            [this](const QString &) {
                ++opens;
                return 123;
            },
            [this](int fd, unsigned long request, unsigned long arg) {
                if (fd != 123) {
                    qFatal("Unexpected test descriptor");
                }
                requests.append(request);
                if (interrupted > 0) {
                    --interrupted;
                    errno = EINTR;
                    return -1;
                }
                if (request == errorRequest) {
                    errno = code;
                    return -1;
                }
                if (request == I2C_FUNCS) {
                    *reinterpret_cast<unsigned long *>(arg) = mask;
                } else if (request == I2C_SLAVE) {
                    addresses.append(int(arg));
                } else if (request == I2C_SMBUS) {
                    auto *data = reinterpret_cast<i2c_smbus_ioctl_data *>(arg);
                    int kind = data->read_write == I2C_SMBUS_READ ? 0 : 1;
                    QByteArray bytes;
                    int value = data->data->byte;
                    if (data->size == I2C_SMBUS_WORD_DATA) {
                        kind = 2;
                        value = data->data->word;
                    } else if (data->size == I2C_SMBUS_BLOCK_DATA) {
                        kind = 3;
                        bytes = QByteArray(reinterpret_cast<char *>(&data->data->block[1]),
                                           data->data->block[0]);
                    } else if (data->size != I2C_SMBUS_BYTE_DATA) {
                        qFatal("Unexpected SMBus operation");
                    }
                    transfers.append({kind, addresses.last(), data->command, value, bytes,
                                      QThread::currentThreadId()});
                    if (kind == 0) {
                        data->data->byte = 0x42;
                    }
                } else {
                    qFatal("Unexpected ioctl, including any forced slave selection");
                }
                return 0;
            },
            [this](int) { ++closes; }
        };
    }
};
}

class SmbusTests : public QObject
{
    Q_OBJECT
private slots:
    void cleanup()
    {
        qputenv("OMANEON_SMBUS", "0");
    }

    void enumerationAndStableIds()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(tree.adapter("0000:01:00.0", 7, "NVIDIA i2c adapter 1 at 1:00.0"));
        QVERIFY(tree.adapter("0000:01:00.0", 9, "NVIDIA i2c adapter 2 at 1:00.0"));
        QVERIFY(tree.adapter("0000:00:02.0", 2, "Intel display", "0x038000", "0x8086"));
        QVERIFY(tree.adapter("0000:00:1f.4", 0, "Chipset SMBus", "0x0c0500", "0x8086"));
        QVERIFY(tree.adapter("0000:02:00.0", 12, "Broken PCI"));
        QVERIFY(QFile::remove(tree.sys + "/devices/0000:02:00.0/subsystem_vendor"));
        QVERIFY(put(tree.sys + "/bus/i2c/devices/i2c-20/name", "Orphan"));
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        const auto endpoints = enumerator.endpoints();
        QCOMPARE(endpoints.size(), 4);
        QCOMPARE(tree.opens.load(), 0);
        QVERIFY(tree.bus->transactions().isEmpty());
        QMap<QString, QString> ids;
        for (auto ep : endpoints) {
            ep.address = 0x67;
            ids[ep.name] = ep.id();
            QCOMPARE(ep.bus, "smbus");
            QCOMPARE(ep.adapter.size(), 6);
            QCOMPARE(ep.adapter.value("pciDevice").toUInt(), 0x2504u);
            QCOMPARE(ep.adapter.value("pciSubsystemVendor").toUInt(), 0x1043u);
            QCOMPARE(ep.adapter.value("pciSubsystemDevice").toUInt(), 0x87f3u);
            QVERIFY(ep.adapter.value("pciClass").toUInt() >> 16 == 3);
            QVERIFY(!ep.id().contains("i2c-"));
        }
        QSignalSpy changed(&enumerator, &DeviceEnumerator::changed);
        enumerator.rescan();
        QCOMPARE(changed.size(), 0);
        const QString root = tree.sys + "/bus/i2c/devices/";
        QVERIFY(QFile::remove(root + "i2c-4"));
        QVERIFY(QFile::remove(root + "i2c-7"));
        QVERIFY(QFile::link(tree.sys + "/devices/0000:01:00.0/i2c-4", root + "i2c-7"));
        QVERIFY(QFile::link(tree.sys + "/devices/0000:01:00.0/i2c-7", root + "i2c-4"));
        enumerator.rescan();
        QCOMPARE(changed.size(), 1);
        for (auto ep : enumerator.endpoints()) {
            ep.address = 0x67;
            QCOMPARE(ep.id(), ids.value(ep.name));
        }
        QCOMPARE(tree.opens.load(), 0);
    }

    void readableAuditLog()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(put(tree.sys + "/devices/0000:01:00.0/subsystem_device", "0x8818"));
        QVERIFY(!plugin(tree, source("return false;"), "a.js").isEmpty());
        QVERIFY(!plugin(tree, source(), "b.js").isEmpty());
        const auto identity = QString("adapter \"NVIDIA i2c adapter 0 at 1:00.0\" pci 10de:2504 "
                                      "subsystem 1043:8818 class 030000 address 0x67 plugin ");
        QTest::ignoreMessage(QtInfoMsg, qPrintable("SMBus probe: " + identity + "a.js -> no match"));
        QTest::ignoreMessage(QtInfoMsg, qPrintable("SMBus probe: " + identity + "b.js -> match"));
        QTest::ignoreMessage(QtInfoMsg, qPrintable("SMBus device created: " + identity + "b.js"));
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
        manager.start();
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("running"));
        manager.shutdown();
    }

    void kernelBusSymlinkLayout()
    {
        Tree tree;
        // Linux i2c-core exposes bus symlinks to adapters under their PCI function, beside clients.
        const QString pci = "pci0000:00/0000:00:01.0/0000:01:00.0";
        QVERIFY(tree.adapter(pci, 17, "NVIDIA i2c adapter 1 at 1:00.0"));
        QVERIFY(tree.adapter(pci, 18, "NVIDIA i2c adapter 2 at 1:00.0"));
        const QString root = tree.sys + "/bus/i2c/devices/";
        const QString adapter = tree.sys + "/devices/" + pci + "/i2c-17";
        QVERIFY(put(adapter + "/17-0050/name", "Client, not an adapter"));
        QVERIFY(QFile::link(adapter + "/17-0050", root + "17-0050"));
        QVERIFY(QFileInfo(root + "i2c-17").isSymLink());
        QVERIFY(QFileInfo(root + "17-0050").isSymLink());
        QVERIFY(!QFileInfo::exists(tree.sys + "/class/i2c-adapter"));
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        const auto endpoints = enumerator.endpoints();
        QCOMPARE(endpoints.size(), 2);
        QStringList names;
        for (const auto &endpoint : endpoints) {
            names.append(endpoint.name);
            QVERIFY(endpoint.path.startsWith("0000:01:00.0:"));
            QCOMPARE(endpoint.adapter.value("pciDevice").toUInt(), 0x2504u);
        }
        names.sort();
        QCOMPARE(names, (QStringList{"NVIDIA i2c adapter 1 at 1:00.0",
                                     "NVIDIA i2c adapter 2 at 1:00.0"}));
        QCOMPARE(tree.opens.load(), 0);
        QVERIFY(tree.bus->transactions().isEmpty());
    }

    void nearestPciAndAmbiguousNamesDenied()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(tree.adapter("0000:01:00.0", 5, "NVIDIA i2c adapter 0 at 1:00.0"));
        QVERIFY(tree.adapter("0000:01:00.0/0000:02:00.0", 6, "Nested chipset", "0x0c0500"));
        QVERIFY(tree.adapter("0000:01:00.0/0000:03:00.0", 7, "Missing nearest identity"));
        QVERIFY(QFile::remove(tree.sys + "/devices/0000:01:00.0/0000:03:00.0/vendor"));
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        QVERIFY(enumerator.endpoints().isEmpty());
        QCOMPARE(tree.opens.load(), 0);
    }

    void hotplugDebounce()
    {
        Tree tree;
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        QSignalSpy changed(&enumerator, &DeviceEnumerator::changed);
        QVERIFY(tree.gpu());
        QTRY_COMPARE(changed.size(), 1);
        QCOMPARE(enumerator.endpoints().size(), 1);
        QTest::qWait(300);
        QCOMPARE(changed.size(), 1);
        QVERIFY(QFile::remove(tree.sys + "/bus/i2c/devices/i2c-4"));
        QTRY_COMPARE(changed.size(), 2);
        QVERIFY(enumerator.endpoints().isEmpty());
        QCOMPARE(tree.opens.load(), 0);
    }

    void readOnlyGate_data()
    {
        QTest::addColumn<QString>("probe");
        QTest::addColumn<QString>("top");
        QTest::addColumn<QString>("match");
        QTest::addColumn<int>("reads");
        QTest::addColumn<bool>("accepted");
        QTest::newRow("positive") << "return bus.readByteData(1) === 0x42;" << ""
            << "return true;" << 1 << true;
        QTest::newRow("write-probe") << "bus.writeByteData(1, 2); return true;" << ""
            << "return true;" << 0 << false;
        QTest::newRow("all-other-access") << R"JS(
            if (Object.keys(bus).join() !== 'readByteData') throw Error('surface');
            for (const key of ['writeByteData','writeWordData','writeBlockData','read','write',
                               'sendByte','readWordData','readBlockData','quick','address','adapter']) {
                let threw = false;
                try { const member = bus[key]; member(1, 2); } catch (e) { threw = true; }
                if (!threw) throw Error('unexpected member');
            }
            if (device.smbus !== undefined) throw Error('device bus during Probe');
            return bus.readByteData(1) === 0x42;
        )JS" << "" << "return true;" << 1 << true;
        QTest::newRow("top-level") << "return true;" << "device.smbus.writeByteData(1,2);"
            << "return true;" << 0 << false;
        QTest::newRow("metadata") << "return true;" << ""
            << "device.smbus.writeByteData(1,2); return true;" << 0 << false;
        QTest::newRow("throw") << "bus.readByteData(1); throw Error('reject');" << ""
            << "return true;" << 1 << false;
        QTest::newRow("primitive-throw") << "throw 1;" << "" << "return true;" << 0 << false;
        QTest::newRow("nonboolean") << "return 1;" << "" << "return true;" << 0 << false;
        QTest::newRow("cap") << "for (let i=0;i<65;i++) bus.readByteData(i); return true;" << ""
            << "return true;" << 64 << false;
        QTest::newRow("caught-cap") << "try { for(let i=0;i<65;i++) bus.readByteData(i); } catch(e) {}"
                                   "return true;" << "" << "return true;" << 64 << false;
    }

    void readOnlyGate()
    {
        QFETCH(QString, probe);
        QFETCH(QString, top);
        QFETCH(QString, match);
        QFETCH(int, reads);
        QFETCH(bool, accepted);
        Tree tree;
        const auto path = plugin(tree, source(probe, "device.smbus.writeByteData(2,3);", {}, {},
                                              match, "[0x67]", top));
        auto bus = adapter(tree.bus);
        SmbusTransport transport(bus, 0x67);
        PluginHost host;
        bool matches = false;
        bool identified = false;
        if (host.load(path) && host.matchAdapter({}, &matches) && matches) {
            host.attachTransport(&transport);
            identified = host.probeSmbus();
        }
        QCOMPARE(identified, accepted);
        QCOMPARE(tree.bus->transactions().size(), reads);
        for (const auto &entry : tree.bus->transactions()) {
            QCOMPARE(entry.kind, 0);
            QCOMPARE(entry.address, 0x67);
        }
        if (accepted) {
            QVERIFY2(host.initialize(), qPrintable(host.error()));
            const auto log = tree.bus->transactions();
            QCOMPARE(log.last().kind, 1);
            QCOMPARE(log.last().address, 0x67);
            QVERIFY(host.shutdown(false));
        }
    }

    void addresses_data()
    {
        QTest::addColumn<QString>("addresses");
        for (const auto &value : {"[0]", "[7]", "[0x78]", "[0x7f]", "[0x80]", "[-1]", "[1.5]",
                                  "[true]", "[0x67,0x67]", "[]", "[8,9,10,11,12]", "'0x67'"}) {
            QTest::newRow(value) << QString(value);
        }
    }

    void addresses()
    {
        QFETCH(QString, addresses);
        Tree tree;
        PluginMetadata metadata;
        QString error;
        QVERIFY(!PluginHost::probe(plugin(tree, source("return true;", {}, {}, {},
                                                       "return true;", addresses)), &metadata, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(tree.bus->transactions().isEmpty());
    }

    void lifecycleAndBlockBounds()
    {
        Tree tree;
        const QString operations = R"JS(
            if (device.smbus.readByteData(1) !== 0x42) throw Error('read');
            device.smbus.writeByteData(2, 0x81);
            device.smbus.writeWordData(3, 0x1234);
            device.smbus.writeBlockData(4, new Uint8Array([1,2,3]));
            for (const bytes of [[], new Array(33).fill(0), [256], [-1], [1.5], 'x']) {
                let threw = false;
                try { device.smbus.writeBlockData(4, bytes); } catch (e) { threw = true; }
                if (!threw) throw Error('bad block accepted');
            }
            for (const fn of [() => device.write([],0), () => device.read(1,0),
                             () => device.sendFeatureReport([],0), () => device.getFeatureReport(0,1)]) {
                let threw = false;
                try { fn(); } catch (e) { threw = true; }
                if (!threw) throw Error('HID allowed');
            }
        )JS";
        const auto path = plugin(tree, source({}, operations, operations, operations));
        // An explicit true Probe authorizes this fictional test device.
        QVERIFY(put(path, source("return bus.readByteData(0) === 0x42;",
                                  operations, operations, operations).toUtf8()));
        SmbusTransport transport(adapter(tree.bus), 0x67);
        PluginHost host;
        QVERIFY(host.load(path));
        host.attachTransport(&transport);
        QVERIFY(host.probeSmbus());
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QVERIFY2(host.renderFrame({qRgb(1,2,3)}), qPrintable(host.error()));
        QVERIFY2(host.shutdown(false), qPrintable(host.error()));
        QVERIFY(!host.shutdown(false));
        const auto log = tree.bus->transactions();
        QCOMPARE(log.size(), 13);
        QCOMPARE(log[0].kind, 0);
        for (int i = 1; i < log.size(); ++i) {
            QCOMPARE(log[i].address, 0x67);
            QCOMPARE(log[i].kind, (i - 1) % 4);
            QCOMPARE(log[i].command, (i - 1) % 4 + 1);
            if (log[i].kind == 2) {
                QCOMPARE(log[i].value, 0x1234);
            } else if (log[i].kind == 3) {
                QCOMPARE(log[i].bytes, QByteArray::fromHex("010203"));
            }
        }
    }

    void metadataCannotAccessBus()
    {
        for (const auto &name : {"Name", "Type", "Addresses", "Size", "LedNames", "LedPositions"}) {
            Tree tree;
            QString text = source();
            const QString declaration = QString("export function %1() {").arg(name);
            text.replace(declaration, declaration + " device.smbus.writeByteData(1,2);");
            const auto path = plugin(tree, text);
            SmbusTransport transport(adapter(tree.bus), 0x67);
            PluginHost host(&transport);
            QVERIFY(!host.load(path));
            QVERIFY(!host.initialize());
            QVERIFY(tree.bus->transactions().isEmpty());
        }
    }

    void initializationNeedsProbe()
    {
        Tree tree;
        const auto path = plugin(tree, source("return true;", "device.smbus.writeByteData(0,1);"));
        SmbusTransport transport(adapter(tree.bus), 0x67);
        PluginHost host;
        QVERIFY(host.load(path));
        host.attachTransport(&transport);
        QVERIFY(!host.initialize());
        QVERIFY(tree.bus->transactions().isEmpty());
    }

    void removedAdapterRevokesTransport()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        auto endpoint = enumerator.endpoints().first();
        endpoint.address = 0x67;
        QString error;
        auto transport = enumerator.open(endpoint, &error);
        QVERIFY(transport);
        PluginHost host;
        QVERIFY(host.load(plugin(tree, source("return bus.readByteData(0) === 0x42;",
            "device.smbus.writeByteData(1,2);", "device.smbus.writeByteData(3,4);"))));
        host.attachTransport(transport.get());
        QVERIFY(host.probeSmbus());
        QVERIFY(host.initialize());
        QVERIFY(QFile::remove(tree.sys + "/bus/i2c/devices/i2c-4"));
        enumerator.rescan();
        QVERIFY(!host.renderFrame({qRgb(1,2,3)}));
        host.shutdown(false);
        QCOMPARE(tree.bus->transactions().size(), 2);
    }

    void hostArgumentBounds()
    {
        Tree tree;
        const QString checks = R"JS(
            for (const fn of [() => device.smbus.readByteData(-1),
                () => device.smbus.readByteData(256), () => device.smbus.readByteData(1.5),
                () => device.smbus.writeByteData(0,256), () => device.smbus.writeWordData(0,65536),
                () => device.smbus.writeWordData(0,-1)]) {
                let threw = false;
                try { fn(); } catch(e) { threw = true; }
                if (!threw) throw Error('argument accepted');
            }
            device.smbus.writeBlockData(255,new Array(32).fill(255));
        )JS";
        SmbusTransport transport(adapter(tree.bus), 0x08);
        PluginHost host;
        QVERIFY(host.load(plugin(tree, source("return bus.readByteData(0) === 0x42;", checks,
            {}, {}, "return true;", "[8,9,10,0x77]"))));
        host.attachTransport(&transport);
        QVERIFY(host.probeSmbus());
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QVERIFY(host.shutdown(false));
        const auto log = tree.bus->transactions();
        QCOMPARE(log.size(), 2);
        QCOMPARE(log.last().address, 0x08);
        QCOMPARE(log.last().bytes, QByteArray(32, char(255)));
    }

    void probeErrorsAndWatchdog()
    {
        Tree tree;
        tree.bus->replies.push_back({false, 0, "NACK"});
        const auto path = plugin(tree, source("try { bus.readByteData(0); } catch(e) {} return true;"));
        SmbusTransport transport(adapter(tree.bus), 0x67);
        PluginHost host;
        QVERIFY(host.load(path));
        host.attachTransport(&transport);
        QVERIFY(!host.probeSmbus());
        QCOMPARE(tree.bus->transactions().size(), 1);
        QVERIFY(!host.probeSmbus());
        QCOMPARE(tree.bus->transactions().size(), 1);
        QVERIFY(!host.initialize());
        QCOMPARE(tree.bus->transactions().size(), 1);
        const auto infinite = plugin(tree, source("while(true) {}"), "infinite.js");
        PluginHost timed(nullptr, 30);
        QVERIFY(timed.load(infinite));
        SmbusTransport other(adapter(tree.bus), 0x67);
        timed.attachTransport(&other);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!timed.probeSmbus());
        QVERIFY(timer.elapsed() < 500);
        QVERIFY(timed.error().contains("budget"));
    }

    void cannotSetAbsentDuringIdentification_data()
    {
        QTest::addColumn<bool>("inMatchAdapter");
        QTest::newRow("MatchAdapter") << true;
        QTest::newRow("Probe") << false;
    }

    void cannotSetAbsentDuringIdentification()
    {
        QFETCH(bool, inMatchAdapter);
        Tree tree;
        const QString allowed = "return true;";
        const QString refused = "device.setAbsent(true); return true;";
        SmbusTransport transport(adapter(tree.bus), 0x67);
        PluginHost host;
        QVERIFY(host.load(plugin(tree, source(inMatchAdapter ? allowed : refused,
            {}, {}, {}, inMatchAdapter ? refused : allowed))));
        bool accepted = false;
        QCOMPARE(host.matchAdapter({}, &accepted), !inMatchAdapter);
        QCOMPARE(accepted, !inMatchAdapter);
        if (!inMatchAdapter) {
            host.attachTransport(&transport);
            QVERIFY(!host.probeSmbus());
        }
        QVERIFY(host.failed());
        QVERIFY(!host.absent());
        QVERIFY2(host.error().contains("setAbsent is only available during Initialize and Render"),
                 qPrintable(host.error()));
        QVERIFY(tree.bus->transactions().isEmpty());
    }

    void hostHelperIntrinsics_data()
    {
        QTest::addColumn<QString>("builtin");
        QTest::addColumn<bool>("inMatch");
        QTest::addColumn<bool>("invokePoison");
        for (const auto &builtin : {"Object.freeze", "Object.create", "Object.assign",
                                   "Object.defineProperty", "Proxy", "TypeError",
                                   "Error", "Reflect.apply", "Array.isArray",
                                   "Uint8Array", "Array.prototype[Symbol.iterator]"}) {
            for (bool inMatch : {false, true}) {
                for (bool invokePoison : {false, true}) {
                    const auto name = QString("%1-%2-%3").arg(builtin,
                        inMatch ? "match" : "module", invokePoison ? "guarded-call" : "captured");
                    QTest::newRow(qPrintable(name)) << QString(builtin) << inMatch << invokePoison;
                }
            }
        }
    }

    void hostHelperIntrinsics()
    {
        QFETCH(QString, builtin);
        QFETCH(bool, inMatch);
        QFETCH(bool, invokePoison);
        Tree tree;
        const auto poison = builtin + " = function() { while (true) {} };";
        const auto probe = invokePoison ? builtin + "(); return true;"
            : QString("return bus.readByteData(0xa0) === 0x42;");
        auto text = source(probe,
            "if (enabled !== false) throw 'parameter sync'; device.smbus.writeBlockData(1,[1,2]);",
            {}, {}, inMatch ? poison + "return true;" : "return true;",
            "[0x67]", inMatch ? QString() : poison);
        text += "export function ControllableParameters() { return ["
            "{property:'enabled',label:'Enabled',type:'boolean',default:true}]; }";
        const auto path = plugin(tree, text);
        PluginHost host(nullptr, 30);
        QElapsedTimer elapsed;
        elapsed.start();
        QVERIFY2(host.load(path), qPrintable(host.error()));
        bool accepted = false;
        QVERIFY2(host.matchAdapter({}, &accepted), qPrintable(host.error()));
        QVERIFY(accepted);
        SmbusTransport transport(adapter(tree.bus), 0x67);
        host.attachTransport(&transport);
        if (invokePoison) {
            QVERIFY(!host.probeSmbus());
            QVERIFY(host.failed());
            QVERIFY2(host.error().contains("budget"), qPrintable(host.error()));
            QVERIFY(elapsed.elapsed() < 500);
            QVERIFY(tree.bus->transactions().isEmpty());
        } else {
            // Replaced intrinsics must never be consulted by any host helper.
            QVERIFY2(host.probeSmbus(), qPrintable(host.error()));
            QVERIFY(host.setProperty("enabled", false));
            QVERIFY2(host.initialize(), qPrintable(host.error()));
            QVERIFY(host.shutdown(false));
            QCOMPARE(tree.bus->transactions().size(), 2);
        }
    }

    void parameterHelperGetterWatchdog()
    {
        Tree tree;
        auto text = source("return true;", {}, {}, {}, "return true;", "[0x67]", R"JS(
            Object.defineProperty(Object.prototype, 'set', {
                get: function() { while (true) {} }
            });
        )JS");
        text += "export function ControllableParameters() { return ["
            "{property:'enabled',label:'Enabled',type:'boolean',default:true}]; }";
        PluginHost host(nullptr, 30);
        QElapsedTimer elapsed;
        elapsed.start();
        // Captured defineProperty still reads inherited descriptor getters: the guard is required.
        QVERIFY(!host.load(plugin(tree, text)));
        QVERIFY(host.failed());
        QVERIFY2(host.error().contains("budget"), qPrintable(host.error()));
        QVERIFY(elapsed.elapsed() < 500);
        QVERIFY(tree.bus->transactions().isEmpty());
    }

    void initializeFailureCleanup()
    {
        Tree tree;
        const auto path = plugin(tree, source("return bus.readByteData(0) === 0x42;",
            "device.smbus.writeByteData(1,2); throw Error('firmware');",
            "device.smbus.writeByteData(9,9);",
            "device.log('cleanup'); device.smbus.writeByteData(8,8);"));
        SmbusTransport transport(adapter(tree.bus), 0x67);
        PluginHost host;
        QSignalSpy logs(&host, &PluginHost::messageLogged);
        QVERIFY(host.load(path));
        host.attachTransport(&transport);
        QVERIFY(host.probeSmbus());
        QVERIFY(!host.initialize());
        QVERIFY(host.failed());
        QVERIFY(!host.renderFrame({qRgb(1,2,3)}));
        host.shutdown(false);
        host.shutdown(false);
        QCOMPARE(logs.size(), 1);
        QCOMPARE(logs[0][0].toString(), "cleanup");
        QCOMPARE(tree.bus->transactions().size(), 2);
        QVERIFY(host.error().contains("firmware"));
    }

    void hidHasNoSmbus()
    {
        Tree tree;
        QString text = source();
        text.replace("return 'smbus';", "return 'hid';");
        text += "export function VendorId() { return 1; }\n"
                "export function ProductId() { return 2; }\n";
        text.replace("export function Initialize() {  }", "export function Initialize() { "
                     "if (device.smbus !== undefined) throw Error('SMBus visible'); }");
        VirtualTransport transport;
        PluginHost host(&transport);
        QVERIFY(host.load(plugin(tree, text)));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QVERIFY(host.shutdown(false));
    }

    void managerDiscovery()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(tree.adapter("0000:00:02.0", 2, "Intel display", "0x030000", "0x8086"));
        // First plugin declines identity; the next plugin may positively identify it.
        QVERIFY(!plugin(tree, source("return bus.readByteData(1) === 0;"), "a.js").isEmpty());
        QVERIFY(!plugin(tree, source("return bus.readByteData(2) === 0x42;",
            "device.smbus.writeByteData(3,4);", "device.smbus.writeWordData(5,6);",
            "device.smbus.writeBlockData(7,[8]);"), "b.js").isEmpty());
        auto *enumerator = new SmbusEnumerator(tree.sys, tree.dev, tree.factory());
        CompositeEnumerator combined({enumerator});
        DeviceManager manager(&combined, {tree.temp.filePath("plugins")});
        manager.start();
        QTRY_COMPARE(manager.devices().size(), 1);
        const auto device = manager.devices()[0].toObject();
        QCOMPARE(device.value("state").toString(), "running");
        QCOMPARE(device.value("type").toString(), "smbus");
        QCOMPARE(device.value("adapter").toString(), "NVIDIA i2c adapter 0 at 1:00.0");
        QCOMPARE(device.value("plugin").toString(), "b.js");
        QCOMPARE(manager.plugins().size(), 2);
        QCOMPARE(manager.plugins()[0].toObject().value("type").toString(), "smbus");
        manager.setFrame(device.value("id").toString(), {qRgb(1,2,3)});
        QTRY_COMPARE(tree.bus->transactions().size(), 4);
        manager.shutdown();
        const auto log = tree.bus->transactions();
        QCOMPARE(log.size(), 5);
        QCOMPARE(log[0].kind, 0);
        QCOMPARE(log[1].kind, 0);
        QCOMPARE(log[2].kind, 1);
        QCOMPARE(log[3].kind, 2);
        QCOMPARE(log[4].kind, 3);
        for (const auto &entry : log) {
            QCOMPARE(entry.address, 0x67);
            QVERIFY(entry.thread != QThread::currentThreadId());
        }
        QCOMPARE(tree.opens.load(), 1);
    }

    void absentIsNotFailedOrRetried()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        tree.bus->replies.push_back({false, 0, "NACK"});
        QVERIFY(!plugin(tree, source()).isEmpty());
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
        QSignalSpy changed(&manager, &DeviceManager::changed);
        manager.start();
        QTRY_COMPARE(tree.bus->transactions().size(), 1);
        QTRY_VERIFY(changed.size() >= 2);
        QVERIFY(manager.devices().isEmpty());
        // An unrelated enumerator signal must not cause repeated I/O.
        emit enumerator.changed();
        QTest::qWait(100);
        QCOMPARE(tree.bus->transactions().size(), 1);
        QVERIFY(manager.devices().isEmpty());
        QVERIFY(tree.adapter("0000:01:00.0", 6, "NVIDIA i2c adapter 1 at 1:00.0"));
        enumerator.rescan();
        QTRY_COMPARE(manager.devices().size(), 2);
        manager.shutdown();
        QCOMPARE(tree.bus->transactions().size(), 3);
    }

    void adapterAdditionPreservesLiveSession()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;",
            "device.smbus.writeByteData(1,1);", "device.smbus.writeByteData(2,2);",
            "device.smbus.writeByteData(3,3);",
            "return adapter.name.startsWith('NVIDIA');")).isEmpty());
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
        manager.start();
        QTRY_COMPARE(tree.bus->transactions().size(), 2);
        QTRY_COMPARE(manager.devices().size(), 1);
        const auto id = manager.devices().first().toObject()["id"].toString();
        QVERIFY(tree.adapter("0000:02:00.0", 5, "Other display"));
        enumerator.rescan();
        QTest::qWait(100);
        manager.setFrame(id, {qRgb(1,2,3)});
        QTRY_COMPARE(tree.bus->transactions().size(), 3);
        const auto log = tree.bus->transactions();
        QCOMPARE(log[0].command, 0xa0);
        QCOMPARE(log[1].command, 1);
        QCOMPARE(log[2].command, 2);
        QCOMPARE(log[0].thread, log[2].thread);
        QVERIFY(QFile::remove(tree.sys + "/bus/i2c/devices/i2c-5"));
        enumerator.rescan();
        manager.setFrame(id, {qRgb(4,5,6)});
        QTRY_COMPARE(tree.bus->transactions().size(), 4);
        QCOMPARE(tree.opens.load(), 1);
        manager.shutdown();
        QCOMPARE(tree.bus->transactions().size(), 5);
        QCOMPARE(tree.bus->transactions().last().command, 3);
    }

    void replacementWaitsForThreadExit_data()
    {
        QTest::addColumn<bool>("renumber");
        QTest::newRow("remove-readd") << false;
        QTest::newRow("route-change") << true;
    }

    void replacementWaitsForThreadExit()
    {
        QFETCH(bool, renumber);
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;",
            "device.smbus.writeByteData(1,1);", "device.smbus.writeByteData(2,2);",
            "device.log('cleanup'); device.pause(250); "
            "try { device.smbus.writeByteData(0xf1,1); } catch(e) {}" )).isEmpty());
        GenerationBuses generations;
        auto *enumerator = new SmbusEnumerator(tree.sys, tree.dev, generations.factory(tree));
        CompositeEnumerator combined({enumerator});
        DeviceManager manager(&combined, {tree.temp.filePath("plugins")});
        manager.start();
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(manager.devices().first().toObject()["state"].toString(), QString("running"));
        const auto id = manager.devices().first().toObject()["id"].toString();
        QSignalSpy changed(enumerator, &DeviceEnumerator::changed);
        QVERIFY(QFile::remove(tree.sys + "/bus/i2c/devices/i2c-4"));
        if (!renumber) {
            enumerator->rescan();
            QVERIFY(manager.devices().isEmpty());
        }
        QVERIFY(tree.adapter("0000:01:00.0", 9, "NVIDIA i2c adapter 0 at 1:00.0"));
        generations.trace->invalidatedThrough = 1;
        enumerator->rescan();
        QCOMPARE(changed.size(), renumber ? 1 : 2);
        QTest::qWait(100);
        QCOMPARE(generations.opens.load(), 1);
        QTRY_COMPARE(generations.opens.load(), 2);
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(manager.devices().first().toObject()["state"].toString(), QString("running"));
        QCOMPARE(manager.devices().first().toObject()["id"].toString(), id);
        QCOMPARE(generations.trace->probes.load(), 2);
        QVERIFY(!generations.trace->overlappingOwners);
        QVERIFY(!generations.trace->useAfterInvalidate);
        QVERIFY(generations.buses.first().expired());
        QVERIFY(!generations.buses.last().expired());
        const auto log = generations.trace->transactions();
        QCOMPARE(log.size(), 4);
        QCOMPARE(log[0], qMakePair(1, 0xa0));
        QCOMPARE(log[1], qMakePair(1, 1));
        QCOMPARE(log[2], qMakePair(2, 0xa0));
        QCOMPARE(log[3], qMakePair(2, 1));
        QCOMPARE(generations.nodes, (QList<QString>{tree.dev + "/i2c-4", tree.dev + "/i2c-9"}));
        manager.shutdown();
    }

    void resumeReopensBackend_data()
    {
        QTest::addColumn<bool>("renumber");
        QTest::newRow("same-node") << false;
        QTest::newRow("renumbered") << true;
    }

    void resumeReopensBackend()
    {
        QFETCH(bool, renumber);
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;",
            "device.smbus.writeByteData(1,1);", {},
            "device.smbus.writeByteData(0xf0,1); device.pause(200); "
            "device.smbus.writeByteData(0xf1,1);")).isEmpty());
        GenerationBuses generations;
        auto *enumerator = new SmbusEnumerator(tree.sys, tree.dev, generations.factory(tree));
        CompositeEnumerator combined({enumerator});
        DeviceManager manager(&combined, {tree.temp.filePath("plugins")});
        manager.setResumePolicy(20, {});
        QSignalSpy suspended(&manager, &DeviceManager::suspended);
        manager.start();
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(manager.devices().first().toObject()["state"].toString(), QString("running"));
        const auto id = manager.devices().first().toObject()["id"].toString();
        manager.suspend();
        QTRY_COMPARE(generations.trace->shutdownStarted.load(), 1);
        if (renumber) {
            QVERIFY(QFile::remove(tree.sys + "/bus/i2c/devices/i2c-4"));
            QVERIFY(tree.adapter("0000:01:00.0", 9, "NVIDIA i2c adapter 0 at 1:00.0"));
        }
        manager.resume();
        QCOMPARE(generations.opens.load(), 1);
        QTRY_COMPARE(suspended.size(), 1);
        // All old cleanup transactions have ended before the resumed probe is permitted.
        generations.trace->invalidatedThrough = 1;
        QTRY_COMPARE(generations.opens.load(), 2);
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(manager.devices().first().toObject()["state"].toString(), QString("running"));
        QCOMPARE(manager.devices().first().toObject()["id"].toString(), id);
        QCOMPARE(generations.trace->shutdownEnded.load(), 1);
        QVERIFY(!generations.trace->overlappingOwners);
        QVERIFY(!generations.trace->useAfterInvalidate);
        QVERIFY(generations.buses.first().expired());
        QVERIFY(!generations.buses.last().expired());
        const auto log = generations.trace->transactions();
        QCOMPARE(log.mid(0, 5), (QList<QPair<int, int>>{
            {1, 0xa0}, {1, 1}, {1, 0xf0}, {1, 0xf1}, {2, 0xa0}}));
        QCOMPARE(generations.nodes.last(), tree.dev + (renumber ? "/i2c-9" : "/i2c-4"));
        manager.shutdown();
    }

    void resumeRetriesDiscovery_data()
    {
        QTest::addColumn<bool>("recovers");
        QTest::addColumn<bool>("renumber");
        QTest::newRow("recovers-on-second-retry") << true << false;
        QTest::newRow("exhausts-five-retries") << false << false;
        QTest::newRow("route-changes-before-retry") << true << true;
    }

    void resumeRetriesDiscovery()
    {
        QFETCH(bool, recovers);
        QFETCH(bool, renumber);
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(tree.adapter("0000:01:00.0", 5, "NVIDIA i2c adapter 1 at 1:00.0"));
        auto absent = std::make_shared<FakeSmbusBus>();
        absent->replies.assign(8, {false, 0, "NACK"});
        QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;",
            "device.smbus.writeByteData(1, 1);")).isEmpty());
        SmbusEnumerator enumerator(tree.sys, tree.dev,
            [&](const QString &node) { return node == tree.dev + "/i2c-5" ? absent : tree.factory()(node); });
        DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
        const QList<int> intervals{15, 30, 60, 120, 240};
        manager.setResumePolicy(20, intervals);
        QSignalSpy suspended(&manager, &DeviceManager::suspended);
        manager.start();
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(absent->transactions().size(), 1);
        const auto id = manager.devices().first().toObject().value("id").toString();
        manager.suspend();
        QTRY_COMPARE(suspended.size(), 1);

        const int retries = recovers ? 2 : intervals.size();
        // The first post-resume probe fails. Each scripted NACK must be read-only.
        tree.bus->replies.assign(recovers ? retries : retries + 1, {false, 0, "NACK"});
        bool renumbered = false;
        connect(&manager, &DeviceManager::changed, &manager, [&] {
            if (renumber && !renumbered && tree.bus->transactions().size() == 3) {
                renumbered = true;
                QVERIFY(QFile::remove(tree.sys + "/bus/i2c/devices/i2c-4"));
                QVERIFY(tree.adapter("0000:01:00.0", 9, "NVIDIA i2c adapter 0 at 1:00.0"));
            }
        });
        if (recovers) {
            QTest::ignoreMessage(QtInfoMsg, qPrintable("SMBus device found on resume retry: " + id));
        } else {
            QTest::ignoreMessage(QtWarningMsg, qPrintable("SMBus resume retries exhausted: " + id));
        }
        manager.resume();
        const int expectedTransactions = 2 + 1 + retries + (recovers ? 1 : 0);
        QTRY_COMPARE(tree.bus->transactions().size(), expectedTransactions);
        QTRY_COMPARE(manager.devices().size(), recovers ? 1 : 0);
        QTest::qWait(intervals.last() + 20);
        const auto log = tree.bus->transactions();
        QCOMPARE(log.size(), expectedTransactions);
        QCOMPARE(tree.opens.load(), 2 + retries);
        QCOMPARE(absent->transactions().size(), 2);
        QCOMPARE(renumbered, renumber);
        for (int attempt = 0; attempt <= retries; ++attempt) {
            const auto &probe = log[2 + attempt];
            QCOMPARE(probe.address, 0x67);
            QCOMPARE(probe.kind, 0);
            QCOMPARE(probe.command, 0xa0);
            if (attempt > 0) {
                const auto gap = probe.time - log[1 + attempt].time;
                QVERIFY(gap >= std::chrono::milliseconds(intervals[attempt - 1]));
            }
        }
        if (recovers) {
            QCOMPARE(log.last().kind, 1);
            QCOMPARE(log.last().command, 1);
            QCOMPARE(manager.devices().first().toObject().value("id").toString(), id);
        }
    }

    void resumeInitializeFailureEndsRetries()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;",
            "device.smbus.writeByteData(1, 1);")).isEmpty());
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
        manager.setResumePolicy(20, {15, 30});
        QSignalSpy suspended(&manager, &DeviceManager::suspended);
        manager.start();
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("running"));
        manager.suspend();
        QTRY_COMPARE(suspended.size(), 1);

        // Probe matches after resume, so the device is no longer missing when Initialize fails.
        tree.bus->replies.assign({{true, 0x42, {}}, {false, 0, "NACK"}});
        QTest::failOnWarning(QRegularExpression("SMBus resume retries exhausted"));
        manager.resume();
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("failed"));
        QTest::qWait(120);
        QCOMPARE(tree.bus->transactions().size(), 4);
        manager.shutdown();
    }

    void newSuspendCancelsSmbusRetries()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(!plugin(tree, source()).isEmpty());
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
        constexpr int retryMs = 200;
        manager.setResumePolicy(20, {retryMs});
        QSignalSpy suspended(&manager, &DeviceManager::suspended);
        QSignalSpy changed(&manager, &DeviceManager::changed);
        manager.start();
        QTRY_COMPARE(manager.devices().size(), 1);
        manager.suspend();
        QTRY_COMPARE(suspended.size(), 1);

        tree.bus->replies.assign(2, {false, 0, "NACK"});
        changed.clear();
        manager.resume();
        QTRY_VERIFY(changed.size() >= 2);
        QCOMPARE(tree.bus->transactions().size(), 2);
        manager.suspend();
        QTRY_COMPARE(suspended.size(), 2);
        QTest::qWait(retryMs + 20);
        QCOMPARE(tree.bus->transactions().size(), 2);

        manager.resume();
        QTRY_COMPARE(manager.devices().size(), 1);
        QCOMPARE(tree.bus->transactions().size(), 4);
    }

    void smbusRetryWakesIdleDaemon()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        const auto previous = qgetenv("OMANEON_CONFIG_DIR");
        const auto restoreConfig = qScopeGuard([&] {
            if (previous.isNull()) {
                qunsetenv("OMANEON_CONFIG_DIR");
            } else {
                qputenv("OMANEON_CONFIG_DIR", previous);
            }
        });
        qputenv("OMANEON_CONFIG_DIR", tree.temp.filePath("config").toUtf8());
        QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;", {},
            "device.smbus.writeBlockData(1, device.colors());")).isEmpty());
        class FakeSleep final : public SleepNotifier
        {
        public:
            bool held = false;
            void inhibit() override { held = true; }
            void release() override { held = false; }
            void prepare(bool sleeping) { emit preparingForSleep(sleeping); }
        } sleep;
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        const auto socket = tree.temp.filePath("daemon.sock");
        Daemon daemon(socket, &enumerator, {tree.temp.filePath("plugins")});
        daemon.setSleepNotifier(&sleep);
        daemon.setIdlePolicy(2, 60000);
        daemon.setResumePolicy(20, {500});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        DaemonClient client(socket);
        client.startMonitoring(20);
        QTRY_VERIFY(client.connected());
        client.setFillColor("#00ff00");
        const auto lastBytes = [&] {
            const auto log = tree.bus->transactions();
            return log.isEmpty() ? QByteArray() : log.last().bytes;
        };
        QTRY_COMPARE(lastBytes(), QByteArray::fromHex("00ff00"));
        QTRY_VERIFY(client.status().value("idle").toBool());

        sleep.prepare(true);
        QTRY_VERIFY(!sleep.held);
        QTRY_VERIFY(!client.status().value("idle").toBool());
        const auto before = tree.bus->transactions().size();
        tree.bus->replies.push_back({false, 0, "NACK"});
        client.setFillColor("#0000ff");
        QTRY_COMPARE(client.fillColor(), QString("#0000ff"));
        sleep.prepare(false);
        QTRY_COMPARE(tree.bus->transactions().size(), before + 1);
        QTRY_VERIFY(client.status().value("idle").toBool());
        QTRY_COMPARE(lastBytes(), QByteArray::fromHex("0000ff"));
        QTRY_VERIFY(client.status().value("idle").toBool());
    }

    void stuckOwnerBlocksReplacement()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;", {},
            "device.smbus.writeByteData(2,2);")).isEmpty());
        struct Gate {
            std::mutex mutex;
            std::condition_variable changed;
            bool released = false;
            std::atomic<bool> entered{false};
            ~Gate() { release(); }
            void release()
            {
                std::lock_guard<std::mutex> lock(mutex);
                released = true;
                changed.notify_one();
            }
        } gate;
        tree.bus->onTransaction = [&](const Transaction &transaction) {
            if (transaction.command == 2) {
                gate.entered = true;
                std::unique_lock<std::mutex> lock(gate.mutex);
                gate.changed.wait(lock, [&] { return gate.released; });
            }
        };
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
        // Release even if an assertion fails, before the manager joins its workers.
        const auto release = qScopeGuard([&] { gate.release(); });
        manager.start();
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(manager.devices().first().toObject()["state"].toString(), QString("running"));
        const auto id = manager.devices().first().toObject()["id"].toString();
        manager.setFrame(id, {qRgb(1,2,3)});
        QTRY_VERIFY(gate.entered.load());
        QTest::ignoreMessage(QtWarningMsg,
            qPrintable("SMBus worker stop timed out; replacement blocked: " + id));
        QVERIFY(QFile::remove(tree.sys + "/bus/i2c/devices/i2c-4"));
        enumerator.rescan();
        QVERIFY(tree.adapter("0000:01:00.0", 9, "NVIDIA i2c adapter 0 at 1:00.0"));
        enumerator.rescan();
        int ticks = 0;
        QTimer heartbeat;
        connect(&heartbeat, &QTimer::timeout, &manager, [&] { ++ticks; });
        heartbeat.start(10);
        QTest::qWait(3300);
        QVERIFY(ticks > 100);
        QVERIFY(manager.devices().isEmpty());
        QCOMPARE(tree.opens.load(), 1);
        QCOMPARE(tree.bus->transactions().size(), 2);
        gate.release();
        QTest::qWait(150);
        emit enumerator.changed();
        QTest::qWait(100);
        QCOMPARE(tree.opens.load(), 1);
        QVERIFY(manager.devices().isEmpty());
        manager.shutdown();
    }

    void managerInitializeFailure()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(!plugin(tree, source("return bus.readByteData(0) === 0x42;",
            "throw Error('unknown firmware');", "device.smbus.writeByteData(1,1);",
            "try { device.smbus.writeByteData(2,2); } catch(e) {}" )).isEmpty());
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
        manager.start();
        QTRY_COMPARE(manager.devices().size(), 1);
        QCOMPARE(manager.devices()[0].toObject().value("state").toString(), "failed");
        QVERIFY(manager.devices()[0].toObject().value("error").toString().contains("unknown firmware"));
        manager.shutdown();
        QCOMPARE(tree.bus->transactions().size(), 1);
    }

    void adapterSerialization()
    {
        Tree tree;
        tree.bus->delayUs = 100;
        const auto path = plugin(tree, source(
            "bus.readByteData(0); device.pause(15); return bus.readByteData(2) === 0x42;",
            "for(let i=0;i<40;i++) device.smbus.writeByteData(1,2);"));
        auto shared = adapter(tree.bus);
        std::atomic<int> successes{0};
        const auto run = [&](int address) {
            SmbusTransport transport(shared, address);
            PluginHost host;
            if (!host.load(path)) {
                return;
            }
            host.attachTransport(&transport);
            {
                auto lock = transport.probeLock();
                while (!lock.owns_lock()) {
                    lock = transport.probeLock();
                }
                if (!host.probeSmbus()) {
                    return;
                }
            }
            if (host.initialize() && host.shutdown(false)) {
                ++successes;
            }
        };
        std::thread first(run, 0x67);
        std::thread second(run, 0x68);
        first.join();
        second.join();
        QCOMPARE(successes.load(), 2);
        QVERIFY(!tree.bus->overlap.load());
        QCOMPARE(tree.bus->transactions().size(), 84);
        QList<int> readAddresses;
        for (const auto &entry : tree.bus->transactions()) {
            QVERIFY(entry.address == 0x67 || entry.address == 0x68);
            if (entry.kind == 0) {
                readAddresses.append(entry.address);
            }
        }
        QCOMPARE(readAddresses.size(), 4);
        QCOMPARE(readAddresses[0], readAddresses[1]);
        QCOMPARE(readAddresses[2], readAddresses[3]);
        QVERIFY(readAddresses[0] != readAddresses[2]);
    }

    void disableSwitch()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        int constructions = 0;
        QList<DeviceEnumerator *> children;
        const auto factory = [&]() -> DeviceEnumerator * {
            ++constructions;
            return new SmbusEnumerator(tree.sys, tree.dev, tree.factory());
        };
        qputenv("OMANEON_SMBUS", "0");
        HostConfig::addSmbus(&children, tree.temp.path(), factory);
        QCOMPARE(constructions, 0);
        qputenv("OMANEON_SMBUS", "1");
        QVERIFY(put(tree.temp.filePath("config.json"), "{\"smbus\":false}"));
        HostConfig::addSmbus(&children, tree.temp.path(), factory);
        QCOMPARE(constructions, 0);
        QCOMPARE(tree.opens.load(), 0);
        QVERIFY(put(tree.temp.filePath("config.json"), "{}"));
        HostConfig::addSmbus(&children, tree.temp.path(), factory);
        QCOMPARE(constructions, 1);
        QCOMPARE(tree.opens.load(), 0);
        qDeleteAll(children);
        qputenv("OMANEON_SMBUS", "0");
    }

    void ioctlSemantics()
    {
        Ioctls fake;
        {
            I2cDevBus bus("unused-fake-node", fake.calls());
            QCOMPARE(bus.readByteData(0x67, 0xa0).value, 0x42);
            QVERIFY(bus.writeByteData(0x68, 1, 255).ok);
            QVERIFY(bus.writeWordData(0x67, 2, 0x1234).ok);
            QVERIFY(bus.writeBlockData(0x67, 3, QByteArray::fromHex("aabbcc")).ok);
            QVERIFY(bus.writeBlockData(0x67, 3, QByteArray(32, char(0xa5))).ok);
            QVERIFY(!bus.writeBlockData(0x67, 3, {}).ok);
            QVERIFY(!bus.writeBlockData(0x67, 3, QByteArray(33, 0)).ok);
            QVERIFY(!bus.readByteData(7, 0).ok);
            QVERIFY(!bus.readByteData(0x78, 0).ok);
            QVERIFY(!bus.readByteData(0x67, 256).ok);
            QVERIFY(!bus.writeByteData(0x67, 0, 256).ok);
            QVERIFY(!bus.writeWordData(0x67, 0, 65536).ok);
        }
        QCOMPARE(fake.opens, 1);
        QCOMPARE(fake.closes, 1);
        QCOMPARE(fake.requests.count(I2C_FUNCS), 1);
        QCOMPARE(fake.requests.count(I2C_SLAVE), 5);
        QCOMPARE(fake.requests.count(I2C_SMBUS), 5);
        QCOMPARE(fake.addresses, QList<int>({0x67, 0x68, 0x67, 0x67, 0x67}));
        QCOMPARE(fake.transfers[2].value, 0x1234);
        QCOMPARE(fake.transfers[3].bytes, QByteArray::fromHex("aabbcc"));
        QCOMPARE(fake.transfers[4].bytes.size(), 32);
    }

    void functionalityRefusal()
    {
        for (unsigned long bit : {I2C_FUNC_SMBUS_READ_BYTE_DATA, I2C_FUNC_SMBUS_WRITE_BYTE_DATA,
                                  I2C_FUNC_SMBUS_WRITE_WORD_DATA, I2C_FUNC_SMBUS_WRITE_BLOCK_DATA}) {
            Ioctls fake;
            fake.mask &= ~bit;
            {
                I2cDevBus bus("unused-fake-node", fake.calls());
                const auto result = bus.readByteData(0x67, 0);
                QVERIFY(!result.ok);
                QVERIFY(result.error.contains("functionality"));
                QVERIFY(!bus.readByteData(0x67, 0).ok);
            }
            QCOMPARE(fake.requests, QList<unsigned long>{I2C_FUNCS});
        }
    }

    void ioctlErrors_data()
    {
        QTest::addColumn<int>("code");
        QTest::addColumn<QString>("message");
        QTest::newRow("busy") << EBUSY << "kernel driver";
        QTest::newRow("nack") << ENXIO << "NACK";
        QTest::newRow("timeout") << ETIMEDOUT << "timed out";
        QTest::newRow("access") << EACCES << "udev";
    }

    void ioctlErrors()
    {
        QFETCH(int, code);
        QFETCH(QString, message);
        Ioctls fake;
        fake.errorRequest = code == EBUSY ? I2C_SLAVE : I2C_SMBUS;
        fake.code = code;
        {
            I2cDevBus bus("unused-fake-node", fake.calls());
            const auto result = bus.readByteData(0x67, 0);
            QVERIFY(!result.ok);
            QVERIFY2(result.error.contains(message), qPrintable(result.error));
        }
        QCOMPARE(fake.requests.count(fake.errorRequest), 1);
        QVERIFY(fake.transfers.isEmpty());
    }

    void interruptedIoctl()
    {
        Ioctls fake;
        fake.interrupted = 1;
        {
            I2cDevBus bus("unused-fake-node", fake.calls());
            QVERIFY(bus.readByteData(0x67, 0).ok);
        }
        QCOMPARE(fake.requests.count(I2C_FUNCS), 2);
        QCOMPARE(fake.transfers.size(), 1);
    }

    void boundedSetup_data()
    {
        QTest::addColumn<int>("stage");
        QTest::newRow("open") << 0;
        QTest::newRow("functions") << int(I2C_FUNCS);
        QTest::newRow("slave") << int(I2C_SLAVE);
    }

    void boundedSetup()
    {
        QFETCH(int, stage);
        struct State {
            std::mutex mutex;
            std::condition_variable changed;
            bool release = false;
            std::atomic<int> closed{0};
            std::atomic<int> payloads{0};
        };
        auto state = std::make_shared<State>();
        const auto block = [state] {
            std::unique_lock<std::mutex> lock(state->mutex);
            state->changed.wait(lock, [&] { return state->release; });
        };
        I2cDevBus::SystemCalls calls{
            [stage, block](const QString &) {
                if (stage == 0) {
                    block();
                }
                return 123;
            },
            [stage, state, block](int, unsigned long request, unsigned long arg) {
                if (int(request) == stage) {
                    block();
                }
                if (request == I2C_FUNCS) {
                    *reinterpret_cast<unsigned long *>(arg) = functions;
                } else if (request == I2C_SMBUS) {
                    ++state->payloads;
                }
                return 0;
            },
            [state](int) { ++state->closed; }
        };
        bool timedOut;
        {
            I2cDevBus bus("unused-fake-node", calls, 20);
            timedOut = !bus.writeByteData(0x67, 0, 1).ok;
        }
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->release = true;
        }
        state->changed.notify_one();
        QVERIFY(timedOut);
        QTRY_COMPARE(state->closed.load(), 1);
        QCOMPARE(state->payloads.load(), 0);
    }

    void boundedIoctl()
    {
        struct Blocked {
            std::mutex mutex;
            std::condition_variable changed;
            bool release = false;
            std::atomic<int> closed{0};
            std::atomic<int> transfers{0};
        };
        auto state = std::make_shared<Blocked>();
        I2cDevBus::SystemCalls calls{
            [](const QString &) { return 123; },
            [state](int, unsigned long request, unsigned long arg) {
                if (request == I2C_FUNCS) {
                    *reinterpret_cast<unsigned long *>(arg) = functions;
                } else if (request == I2C_SMBUS) {
                    ++state->transfers;
                    std::unique_lock<std::mutex> lock(state->mutex);
                    state->changed.wait(lock, [&] { return state->release; });
                }
                return 0;
            },
            [state](int) { ++state->closed; }
        };
        QElapsedTimer timer;
        timer.start();
        {
            I2cDevBus bus("unused-fake-node", calls, 20);
            QVERIFY(!bus.readByteData(0x67, 0).ok);
            QVERIFY(!bus.writeByteData(0x67, 0, 1).ok);
        }
        QVERIFY(timer.elapsed() < 500);
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->release = true;
        }
        state->changed.notify_one();
        QTRY_COMPARE(state->closed.load(), 1);
        QCOMPARE(state->transfers.load(), 1);
    }

    void runtimeRecoveryWaitsForDetachedIoctl_data()
    {
        QTest::addColumn<bool>("sibling");
        QTest::addColumn<bool>("exhaust");
        QTest::addColumn<bool>("resume");
        QTest::addColumn<bool>("siblingFirst");
        QTest::newRow("retired") << false << false << false << false;
        QTest::newRow("shared-adapter") << true << false << false << false;
        QTest::newRow("sibling-first") << true << false << false << true;
        QTest::newRow("still-blocked") << false << true << false << false;
        QTest::newRow("suspend") << false << false << true << false;
    }

    void runtimeRecoveryWaitsForDetachedIoctl()
    {
        QFETCH(bool, sibling);
        QFETCH(bool, exhaust);
        QFETCH(bool, resume);
        QFETCH(bool, siblingFirst);
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;",
            "device.smbus.writeByteData(1, 1);",
            "device.smbus.writeByteData(2, device.colors()[0]);", {},
            "return true;", sibling ? "[0x67, 0x68]" : "[0x67]")).isEmpty());

        struct State {
            QSemaphore release;
            std::atomic<bool> inFlight{false};
            std::atomic<bool> overlap{false};
            std::atomic<int> probes{0};
            std::atomic<int> siblingProbes{0};
            std::atomic<int> siblingStarts{0};
            std::atomic<int> siblingColor{0};
            std::atomic<int> closed{0};
        };
        auto state = std::make_shared<State>();
        SmbusEnumerator enumerator(tree.sys, tree.dev, [&](const QString &node) {
            const int generation = ++tree.opens;
            I2cDevBus::SystemCalls calls{
                [](const QString &) { return 123; },
                [state, generation, address = 0](int, unsigned long request, unsigned long arg) mutable {
                    if (request == I2C_FUNCS) {
                        *reinterpret_cast<unsigned long *>(arg) = functions;
                    } else if (request == I2C_SLAVE) {
                        address = int(arg);
                    } else if (request == I2C_SMBUS) {
                        auto *data = reinterpret_cast<i2c_smbus_ioctl_data *>(arg);
                        if (state->inFlight) {
                            state->overlap = true;
                        }
                        if (data->read_write == I2C_SMBUS_READ) {
                            ++(address == 0x67 ? state->probes : state->siblingProbes);
                            data->data->byte = 0x42;
                        } else if (address == 0x68) {
                            if (data->command == 1) {
                                ++state->siblingStarts;
                            } else {
                                state->siblingColor = data->data->byte;
                            }
                        } else if (generation == 1 && data->command == 2) {
                            state->inFlight = true;
                            state->release.acquire();
                            state->inFlight = false;
                        }
                    }
                    return 0;
                },
                [state](int) { ++state->closed; }
            };
            return std::make_shared<I2cDevBus>(node, calls, 50);
        });
        DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
        const auto unblock = qScopeGuard([&] { state->release.release(); });
        manager.setRecoveryPolicy({20, exhaust ? 40 : 300}, 5000);
        manager.setResumePolicy(5, {300});
        auto endpoint = enumerator.endpoints().first();
        endpoint.address = 0x67;
        const auto id = endpoint.id();
        endpoint.address = 0x68;
        const auto neighbor = endpoint.id();
        const auto status = [&](const QString &target) {
            for (const auto &value : manager.devices()) {
                auto entry = value.toObject();
                if (entry.value("id") == target) {
                    return entry.value("state").toString();
                }
            }
            return QString();
        };
        manager.start();
        QTRY_COMPARE(status(id), QString("running"));
        if (sibling) {
            QTRY_COMPARE(status(neighbor), QString("running"));
        }
        FailureLog failures(manager, id);
        QTest::ignoreMessage(QtInfoMsg, qPrintable("Skipping SMBus recovery attempt (1/2), adapter busy: " + id));
        if (exhaust) {
            QTest::ignoreMessage(QtWarningMsg, qPrintable("SMBus recovery retries exhausted: " + id));
        }
        manager.setFrame(id, {qRgb(42, 0, 0)});
        QTRY_COMPARE(failures.times.size(), 1);
        QVERIFY(failures.error.contains("timed out"));
        QTest::qWait(110);
        QCOMPARE(status(id), QString("failed"));
        QVERIFY(state->inFlight);
        QCOMPARE(state->probes.load(), 1);
        QCOMPARE(tree.opens.load(), 1);
        if (resume) {
            QSignalSpy suspended(&manager, &DeviceManager::suspended);
            manager.suspend();
            QTRY_COMPARE(suspended.size(), 1);
            manager.resume();
            QTest::qWait(80);
            QCOMPARE(tree.opens.load(), 1);
        }
        state->release.release();
        QTRY_COMPARE(state->closed.load(), 1);
        if (siblingFirst) {
            // The healthy address can reach the retired backend before the next retry.
            QCOMPARE(status(id), QString("failed"));
            manager.setFrame(neighbor, {qRgb(71, 0, 0)});
            QTRY_COMPARE_WITH_TIMEOUT(state->siblingColor.load(), 71, 500);
            QCOMPARE(state->siblingProbes.load(), 1);
        }
        if (exhaust) {
            QTest::qWait(120);
            QCOMPARE(status(id), QString("failed"));
            QCOMPARE(tree.opens.load(), 1);
        } else {
            QTRY_COMPARE(status(id), QString("running"));
            QCOMPARE(tree.opens.load(), 2);
            QCOMPARE(state->probes.load(), 2);
        }
        QVERIFY(!state->overlap);
        if (sibling) {
            QCOMPARE(status(neighbor), QString("running"));
            manager.setFrame(neighbor, {qRgb(77, 0, 0)});
            QTRY_COMPARE(state->siblingColor.load(), 77);
            QCOMPARE(state->siblingProbes.load(), 1);
            QCOMPARE(state->siblingStarts.load(), 1);
        }
        manager.shutdown();
    }

    void caughtTimeoutCannotReuseBackend()
    {
        Tree tree;
        const auto path = plugin(tree, source("return bus.readByteData(0) === 0x42;", {}, R"JS(
            try { device.smbus.writeByteData(2, 3); }
            catch (error) { device.log("caught"); }
        )JS"));
        auto calls = std::make_shared<Ioctls>();
        auto sys = calls->calls();
        sys.ioctl = [calls, invoke = sys.ioctl](int fd, unsigned long request, unsigned long arg) {
            if (request == I2C_SMBUS && reinterpret_cast<i2c_smbus_ioctl_data *>(arg)->command == 2) {
                QThread::msleep(100);
            }
            return invoke(fd, request, arg);
        };
        auto shared = std::make_shared<SmbusAdapter>();
        shared->factory = tree.factory();
        shared->node = tree.dev + "/i2c-4";
        shared->bus = std::make_shared<I2cDevBus>(shared->node, sys, 40);
        SmbusTransport transport(shared, 0x67);
        PluginHost host;
        QSignalSpy logs(&host, &PluginHost::messageLogged);
        QVERIFY(host.load(path));
        host.attachTransport(&transport);
        QVERIFY(host.probeSmbus());
        QVERIFY(host.initialize());
        QVERIFY(host.renderFrame({qRgb(1, 2, 3)}));
        QCOMPARE(logs.size(), 1);
        QTRY_VERIFY(shared->bus->state() == SmbusBus::State::Failed);
        // A sibling's fresh probe can replace the dead backend. The original
        // session must still fail closed even if its plugin caught the error.
        SmbusTransport sibling(shared, 0x68);
        PluginHost peer;
        QVERIFY(peer.load(plugin(tree, source("return bus.readByteData(0) === 0x42;",
            {}, {}, {}, "return true;", "[0x68]"), "peer.js")));
        peer.attachTransport(&sibling);
        QVERIFY(peer.probeSmbus());
        QVERIFY(peer.initialize());
        QVERIFY(host.renderFrame({qRgb(4, 5, 6)}));
        QCOMPARE(logs.size(), 2);
        QCOMPARE(tree.bus->transactions().size(), 1);
        QCOMPARE(tree.bus->transactions().first().address, 0x68);
        QVERIFY(host.shutdown(false));
        QVERIFY(peer.shutdown(false));
    }

    void nativeReturnAtDeadline()
    {
        Tree tree;
        const auto path = plugin(tree, source("return bus.readByteData(0) === 0x42;", {},
            "device.smbus.writeByteData(2, 3);",
            "try { device.smbus.writeByteData(4, 5); } catch (e) { device.log(e.code); }"));
        constexpr int budgetMs = 30;
        tree.bus->onTransaction = [=](const Transaction &transaction) {
            if (transaction.command == 2) {
                // Return right at the deadline, without yielding to the watchdog.
                const auto until = transaction.time + std::chrono::milliseconds(budgetMs);
                while (std::chrono::steady_clock::now() < until) {}
            }
        };
        SmbusTransport transport(adapter(tree.bus), 0x67);
        PluginHost host(nullptr, budgetMs);
        host.setDeviceId("deadline-test");
        QSignalSpy logs(&host, &PluginHost::messageLogged);
        QVERIFY(host.load(path));
        host.attachTransport(&transport);
        QVERIFY(host.probeSmbus());
        QVERIFY(host.initialize());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(
            "deadline-test.*Render exceeded 30 ms budget .*bus operations 1, slowest writeByteData"));
        QVERIFY(!host.renderFrame({qRgb(1, 2, 3)}));
        QVERIFY(host.error().contains("budget"));
        QVERIFY(host.shutdown(false));
        QVERIFY(!host.shutdown(false));
        QCOMPARE(logs.size(), 1);
        QCOMPARE(logs.first().first().toString(), QString("host_refused"));
        QCOMPARE(tree.bus->transactions().size(), 2);
    }

    void runtimeRecoveryAfterSlowSpellWithAsusPlugin()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        const auto previous = qgetenv("OMANEON_CONFIG_DIR");
        const auto restoreConfig = qScopeGuard([&] {
            if (previous.isNull()) {
                qunsetenv("OMANEON_CONFIG_DIR");
            } else {
                qputenv("OMANEON_CONFIG_DIR", previous);
            }
        });
        qputenv("OMANEON_CONFIG_DIR", tree.temp.filePath("config").toUtf8());
        QFile pluginSource(QFINDTESTDATA("../plugins/asus-aura-gpu.js"));
        QVERIFY(pluginSource.open(QIODevice::ReadOnly));
        // Only the blue test frame simulates a clock that under-reports elapsed time.
        // Keep the real clock for the slow-spell and settling checks.
        auto asus = QString::fromUtf8(pluginSource.readAll());
        asus += R"JS(
            const realNow = Date.now;
            let ticks = 0;
            Date.now = () => device.colors()[2] === 255 ? ++ticks : realNow();
        )JS";
        QVERIFY(!plugin(tree, asus, "asus-aura-gpu.js").isEmpty());

        struct FakeEneBus final : public SmbusBus {
            mutable std::mutex mutex;
            QByteArray registers = QByteArray(65536, char(0x5a));
            std::array<int, 16> signature{};
            int pointer = 0;
            std::atomic<int> delayMs{0};
            std::atomic<int> failNextProbes{0};
            std::atomic<int> probeStarts{0};
            std::atomic<bool> overlappingOwners{false};
            std::atomic<bool> writeBeforeProbe{false};
            std::shared_ptr<std::atomic<bool>> lastExit;
            bool probeComplete = false;
            QList<int> observedOriginals;

            FakeEneBus()
            {
                for (int byte = 0; byte < 16; ++byte) {
                    signature[byte] = byte;
                }
                registers.replace(0x1000, 16, QByteArray("AUMA0-E6K5-0107").leftJustified(16, '\0', true));
                registers[0x1c03] = char(19);
                registers[0x8020] = char(0);
            }

            QByteArray directBank() const
            {
                std::lock_guard<std::mutex> lock(mutex);
                return registers.mid(0x8100, 19 * 3);
            }

            int directFlag() const
            {
                std::lock_guard<std::mutex> lock(mutex);
                return uchar(registers[0x8020]);
            }

            QList<int> originals() const
            {
                std::lock_guard<std::mutex> lock(mutex);
                return observedOriginals;
            }

            SmbusResult readByteData(int address, int command) override
            {
                const int delay = delayMs.load();
                if (delay > 0) {
                    QThread::msleep(delay);
                }
                std::lock_guard<std::mutex> lock(mutex);
                if (address != 0x67) {
                    return {false, 0, "Unexpected address"};
                }
                if (command >= 0xa0 && command <= 0xaf) {
                    if (command == 0xa0) {
                        if (lastExit && !lastExit->load()) {
                            overlappingOwners = true;
                        }
                        lastExit = std::make_shared<std::atomic<bool>>(false);
                        thread_local std::unique_ptr<SessionExit> exit;
                        exit = std::make_unique<SessionExit>();
                        exit->ended = lastExit;
                        ++probeStarts;
                        probeComplete = false;
                        if (failNextProbes.load() > 0) {
                            --failNextProbes;
                            return {false, 0, "Simulated probe NACK"};
                        }
                    }
                    if (command == 0xaf) {
                        probeComplete = true;
                    }
                    return {true, signature[command - 0xa0], {}};
                }
                if (command == 0x81) {
                    if (pointer == 0x8020) {
                        observedOriginals.append(uchar(registers[pointer]));
                    }
                    return {true, uchar(registers[pointer]), {}};
                }
                return {false, 0, "Unexpected read"};
            }

            SmbusResult writeByteData(int address, int command, int value) override
            {
                const int delay = delayMs.load();
                if (delay > 0) {
                    QThread::msleep(delay);
                }
                std::lock_guard<std::mutex> lock(mutex);
                if (address != 0x67 || !probeComplete) {
                    writeBeforeProbe = true;
                    return {false, 0, "Write before positive identification"};
                }
                if (command == 0x01) {
                    registers[pointer] = char(value);
                    return {true, 0, {}};
                }
                return {false, 0, "Unexpected byte write"};
            }

            SmbusResult writeWordData(int address, int command, int word) override
            {
                const int delay = delayMs.load();
                if (delay > 0) {
                    QThread::msleep(delay);
                }
                std::lock_guard<std::mutex> lock(mutex);
                if (address != 0x67 || !probeComplete) {
                    writeBeforeProbe = true;
                    return {false, 0, "Write before positive identification"};
                }
                if (command == 0x00) {
                    pointer = ((word & 255) << 8) | (word >> 8);
                    return {true, 0, {}};
                }
                return {false, 0, "Unexpected word write"};
            }

            SmbusResult writeBlockData(int address, int command, const QByteArray &bytes) override
            {
                const int delay = delayMs.load();
                if (delay > 0) {
                    QThread::msleep(delay);
                }
                std::lock_guard<std::mutex> lock(mutex);
                if (address != 0x67 || !probeComplete) {
                    writeBeforeProbe = true;
                    return {false, 0, "Write before positive identification"};
                }
                if (command == 0x03 && pointer + bytes.size() <= registers.size()) {
                    registers.replace(pointer, bytes.size(), bytes);
                    return {true, 0, {}};
                }
                return {false, 0, "Unexpected block write"};
            }
        };

        auto ene = std::make_shared<FakeEneBus>();
        SmbusEnumerator enumerator(tree.sys, tree.dev,
            [&, ene](const QString &node) -> std::shared_ptr<SmbusBus> {
                if (!node.startsWith(tree.dev + '/')) {
                    qFatal("Test backend outside temporary dev root");
                }
                ++tree.opens;
                return ene;
            });
        const auto socket = tree.temp.filePath("daemon.sock");
        const auto resetDelay = qScopeGuard([&] { ene->delayMs = 0; });
        {
            Daemon daemon(socket, &enumerator, {tree.temp.filePath("plugins")});
            daemon.setIdlePolicy(15, 60000);
            daemon.setRecoveryPolicy({300, 600, 1200}, 5000);
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            DaemonClient client(socket);
            client.startMonitoring(20);
            QTRY_VERIFY(client.connected());
            const auto gpuDevice = [&]() -> QVariantMap {
                for (const auto &entry : client.devices()) {
                    const auto map = entry.toMap();
                    if (map.value("type").toString() == "smbus") {
                        return map;
                    }
                }
                return {};
            };
            QTRY_COMPARE(gpuDevice().value("state").toString(), QString("running"));
            const QString id = gpuDevice().value("id").toString();
            bool vanishedAfterRunning = false;
            connect(&client, &DaemonClient::changed, &client, [&] {
                if (client.connected() && gpuDevice().isEmpty()) {
                    vanishedAfterRunning = true;
                }
            });

            // Save a non-default device parameter and let the static effect settle to idle.
            client.setParameter(id, "updatesPerSecond", 10);
            const auto parameterValue = [&]() -> int {
                for (const auto &entry : gpuDevice().value("parameters").toList()) {
                    const auto param = entry.toMap();
                    if (param.value("property").toString() == "updatesPerSecond") {
                        return param.value("value").toInt();
                    }
                }
                return -1;
            };
            QTRY_COMPARE(parameterValue(), 10);
            client.setFillColor("#00ff00");
            QTRY_COMPARE(ene->directBank(), QByteArray::fromHex("0000ff").repeated(19));
            QTRY_VERIFY(client.status().value("idle").toBool());

            // Phase 1: moderate slow spell (40 ms/transfer, within 250 ms) finishes without failing.
            ene->delayMs = 40;
            client.setFillColor("#ff0000");
            QTRY_COMPARE_WITH_TIMEOUT(ene->directBank(), QByteArray::fromHex("ff0000").repeated(19), 8000);
            QCOMPARE(gpuDevice().value("state").toString(), QString("running"));
            QCOMPARE(ene->probeStarts.load(), 1);
            ene->delayMs = 0;
            QTRY_VERIFY(client.status().value("idle").toBool());

            // A 320 ms pointer/data pair must still make progress one LED at a time.
            ene->delayMs = 160;
            client.setFillColor("#ffff00");
            QTRY_VERIFY(ene->directBank().startsWith(QByteArray::fromHex("ff00ff")));
            ene->delayMs = 0;
            QTRY_COMPARE(ene->directBank(), QByteArray::fromHex("ff00ff").repeated(19));
            QTRY_VERIFY(client.status().value("idle").toBool());
            QCOMPARE(ene->probeStarts.load(), 1);

            // Phase 2: force a real watchdog expiry with the under-reporting blue frame clock.
            // The first recovery probe also fails so the daemon reaches idle while failed and the
            // device must stay listed as failed until the second retry recovers it.
            ene->failNextProbes = 1;
            ene->delayMs = 160;
            client.setFillColor("#0000ff");
            QTRY_COMPARE_WITH_TIMEOUT(gpuDevice().value("state").toString(), QString("failed"), 8000);
            QVERIFY(gpuDevice().value("error").toString().contains("budget"));
            ene->delayMs = 0;

            // Wait for the failed recovery probe and confirm the daemon reaches idle while the
            // failed device remains listed with its failure reason.
            QTRY_VERIFY_WITH_TIMEOUT(ene->probeStarts.load() >= 2, 5000);
            QTRY_VERIFY_WITH_TIMEOUT(client.status().value("idle").toBool(), 5000);
            QCOMPARE(gpuDevice().value("state").toString(), QString("failed"));
            QVERIFY(gpuDevice().value("error").toString().contains("budget"));

            // Once the bus is fast again, recovery re-identifies, restores parameters, wakes the
            // daemon from idle and writes the current static color across all 19 LEDs.
            QTRY_COMPARE_WITH_TIMEOUT(gpuDevice().value("state").toString(), QString("running"), 8000);
            QVERIFY(!vanishedAfterRunning);
            QCOMPARE(ene->probeStarts.load(), 3);
            QVERIFY(!ene->overlappingOwners.load());
            QVERIFY(!ene->writeBeforeProbe.load());
            QTRY_COMPARE(parameterValue(), 10);
            QTRY_COMPARE_WITH_TIMEOUT(ene->directBank(), QByteArray::fromHex("00ff00").repeated(19), 8000);
            QTRY_VERIFY_WITH_TIMEOUT(client.status().value("idle").toBool(), 8000);
            // Known limit: the failed session left 0x8020 = 1, so the recovered session observes 1.
            QCOMPARE(ene->originals(), (QList<int>{0, 1}));
        }
        // Clean shutdown of the recovered session writes back its observed original value (1).
        QCOMPARE(ene->directFlag(), 1);
    }

    void runtimeRecoveryBoundedAndHealthyRefill()
    {
        // Part 1: flapping device recovering and failing before healthyMs exhausts its bounded allowance.
        {
            Tree tree;
            QVERIFY(tree.gpu());
            QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;",
                "device.smbus.writeByteData(1, 1);",
                "device.smbus.writeByteData(2, 2);")).isEmpty());
            GenerationBuses generations;
            auto *enumerator = new SmbusEnumerator(tree.sys, tree.dev, generations.factory(tree));
            CompositeEnumerator combined({enumerator});
            DeviceManager manager(&combined, {tree.temp.filePath("plugins")});
            const QList<int> delays{30, 60, 120};
            manager.setRecoveryPolicy(delays, 5000);
            manager.start();
            QTRY_COMPARE(manager.devices().size(), 1);
            QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("running"));
            const QString id = manager.devices().first().toObject().value("id").toString();

            FailureLog failures(manager, id);
            auto failNextRender = [&](int expectedOpens) {
                QTRY_COMPARE(generations.opens.load(), expectedOpens);
                QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("running"));
                std::shared_ptr<FakeSmbusBus> current;
                {
                    std::lock_guard<std::mutex> lock(generations.mutex);
                    current = generations.buses.last().lock();
                }
                QVERIFY(current);
                {
                    std::lock_guard<std::mutex> lock(current->mutex);
                    current->replies.push_back({false, 0, "Scripted runtime NACK"});
                }
                manager.setFrame(id, {qRgb(1, 2, 3)});
                QTRY_COMPARE(failures.times.size(), expectedOpens);
            };

            QTest::ignoreMessage(QtWarningMsg,
                qPrintable("SMBus recovery retries exhausted: " + id));
            // Initial session + 3 recoveries, each failing immediately before healthyMs elapses.
            for (int session = 1; session <= 4; ++session) {
                failNextRender(session);
            }
            QTest::qWait(delays.last() + 120);
            // Must stop retrying once the 3 retries are spent.
            QCOMPARE(generations.opens.load(), 4);
            QCOMPARE(generations.trace->probes.load(), 4);
            QCOMPARE(manager.devices().size(), 1);
            QCOMPARE(manager.devices().first().toObject().value("state").toString(), QString("failed"));
            QVERIFY(!generations.trace->overlappingOwners.load());
            const auto &failureTimes = failures.times;
            QCOMPARE(failureTimes.size(), 4);
            // Confirm increasing delays between failures (including TLS exit + retry timer).
            QVERIFY(failureTimes[1] - failureTimes[0] >= std::chrono::milliseconds(delays[0]));
            QVERIFY(failureTimes[2] - failureTimes[1] >= std::chrono::milliseconds(delays[1]));
            QVERIFY(failureTimes[3] - failureTimes[2] >= std::chrono::milliseconds(delays[2]));
            const auto log = generations.trace->transactions();
            for (int session = 1; session <= 4; ++session) {
                const int idx = (session - 1) * 3;
                QCOMPARE(log[idx], qMakePair(session, 0xa0));
                QCOMPARE(log[idx + 1], qMakePair(session, 1));
                QCOMPARE(log[idx + 2], qMakePair(session, 2));
            }
            manager.shutdown();
        }

        // Part 2: staying healthy past healthyMs refills the allowance so later spells still recover.
        {
            Tree tree;
            QVERIFY(tree.gpu());
            QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;",
                "device.smbus.writeByteData(1, 1);",
                "device.smbus.writeByteData(2, 2);")).isEmpty());
            SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
            DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
            manager.setRecoveryPolicy({25}, 120);
            manager.start();
            QTRY_COMPARE(manager.devices().size(), 1);
            QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("running"));
            const QString id = manager.devices().first().toObject().value("id").toString();

            FailureLog failures(manager, id);
            for (int cycle = 0; cycle < 3; ++cycle) {
                {
                    std::lock_guard<std::mutex> lock(tree.bus->mutex);
                    tree.bus->replies.push_back({false, 0, "Transient runtime NACK"});
                }
                manager.setFrame(id, {qRgb(10 + cycle, 20, 30)});
                QTRY_COMPARE(failures.times.size(), cycle + 1);
                QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("running"));
                // Wait past the sustained healthy period to refill the 1-retry allowance.
                QTest::qWait(180);
            }
            QCOMPARE(tree.opens.load(), 4);
            manager.shutdown();
        }
    }

    void runtimeRecoveryFailedProbeKeepsDeviceVisible_data()
    {
        QTest::addColumn<bool>("recovers");
        QTest::newRow("recovers-on-third-retry") << true;
        QTest::newRow("exhausts-all-retries") << false;
    }

    void runtimeRecoveryFailedProbeKeepsDeviceVisible()
    {
        QFETCH(bool, recovers);
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;",
            "device.smbus.writeByteData(1, 1);",
            "device.smbus.writeByteData(2, 2);")).isEmpty());
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
        const QList<int> delays{20, 40, 80};
        manager.setRecoveryPolicy(delays, 5000);
        bool vanished = false;
        connect(&manager, &DeviceManager::changed, &manager, [&] {
            if (manager.devices().isEmpty()) {
                vanished = true;
            }
        });
        manager.start();
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("running"));
        const QString id = manager.devices().first().toObject().value("id").toString();
        vanished = false;

        // Fail Render, then fail 2 (or all 3) recovery probes with NACK.
        {
            std::lock_guard<std::mutex> lock(tree.bus->mutex);
            tree.bus->replies.push_back({false, 0, "Runtime bus NACK"});
            for (int i = 0; i < (recovers ? 2 : 3); ++i) {
                tree.bus->replies.push_back({false, 0, "Probe NACK during retry"});
            }
        }
        if (!recovers) {
            QTest::ignoreMessage(QtWarningMsg,
                qPrintable("SMBus recovery retries exhausted: " + id));
        }
        FailureLog failures(manager, id);
        manager.setFrame(id, {qRgb(1, 2, 3)});
        QTRY_COMPARE(failures.times.size(), 1);
        const QString originalError = failures.error;
        QVERIFY(originalError.contains("Runtime bus NACK"));

        if (recovers) {
            QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("running"));
            QCOMPARE(tree.opens.load(), 4);
        } else {
            QTRY_COMPARE(tree.opens.load(), 4);
            QTest::qWait(delays.last() + 80);
            QCOMPARE(tree.opens.load(), 4);
            QCOMPARE(manager.devices().size(), 1);
            QCOMPARE(manager.devices().first().toObject().value("state").toString(), QString("failed"));
            QCOMPARE(manager.devices().first().toObject().value("error").toString(), originalError);
        }
        QVERIFY(!vanished);
        // Verify increasing gaps between the failed probe attempts.
        const auto log = tree.bus->transactions();
        QList<std::chrono::steady_clock::time_point> probes;
        for (const auto &entry : log) {
            if (entry.kind == 0 && entry.command == 0xa0) {
                probes.append(entry.time);
            }
        }
        QCOMPARE(probes.size(), 4);
        // Gap between retry 1 -> retry 2 (>= 40 ms) and retry 2 -> retry 3 (>= 80 ms).
        QVERIFY(probes[2] - probes[1] >= std::chrono::milliseconds(delays[1] - 5));
        QVERIFY(probes[3] - probes[2] >= std::chrono::milliseconds(delays[2] - 5));
        manager.shutdown();
    }

    void initializeFailureIsNotRetried()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;",
            "throw Error('unsupported firmware');",
            "device.smbus.writeByteData(1, 1);")).isEmpty());
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
        manager.setRecoveryPolicy({15, 30, 60}, 100);
        manager.start();
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("failed"));
        QTest::qWait(180);
        QCOMPARE(tree.opens.load(), 1);
        QCOMPARE(tree.bus->transactions().size(), 1);
        QCOMPARE(manager.devices().first().toObject().value("state").toString(), QString("failed"));
        manager.shutdown();
    }

    void runtimeRecoveryCancelledByEvents_data()
    {
        QTest::addColumn<QString>("event");
        QTest::newRow("suspend") << QString("suspend");
        QTest::newRow("adapter-removed") << QString("adapter-removed");
        QTest::newRow("adapter-changed") << QString("adapter-changed");
        QTest::newRow("shutdown") << QString("shutdown");
    }

    void runtimeRecoveryCancelledByEvents()
    {
        QFETCH(QString, event);
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;",
            "device.smbus.writeByteData(1, 1);",
            "device.smbus.writeByteData(2, 2);")).isEmpty());
        SmbusEnumerator enumerator(tree.sys, tree.dev, tree.factory());
        DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
        manager.setResumePolicy(20, {50});
        manager.setRecoveryPolicy({200, 400}, 5000);
        manager.start();
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("running"));
        const QString id = manager.devices().first().toObject().value("id").toString();

        {
            std::lock_guard<std::mutex> lock(tree.bus->mutex);
            tree.bus->replies.push_back({false, 0, "Runtime failure"});
        }
        FailureLog failures(manager, id);
        manager.setFrame(id, {qRgb(1, 2, 3)});
        QTRY_COMPARE(failures.times.size(), 1);
        // Allow the failed worker to exit and arm the 200 ms recovery timer.
        QTest::qWait(40);
        QCOMPARE(tree.opens.load(), 1);

        if (event == "suspend") {
            QSignalSpy suspended(&manager, &DeviceManager::suspended);
            manager.suspend();
            QTRY_COMPARE(suspended.size(), 1);
            QTest::qWait(260);
            QCOMPARE(tree.opens.load(), 1);
            manager.resume();
            QTRY_COMPARE(manager.devices().size(), 1);
            QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("running"));
            QCOMPARE(tree.opens.load(), 2);
        } else if (event == "adapter-removed") {
            QVERIFY(QFile::remove(tree.sys + "/bus/i2c/devices/i2c-4"));
            enumerator.rescan();
            QVERIFY(manager.devices().isEmpty());
            QTest::qWait(260);
            QCOMPARE(tree.opens.load(), 1);
            QVERIFY(manager.devices().isEmpty());
        } else if (event == "adapter-changed") {
            QVERIFY(QFile::remove(tree.sys + "/bus/i2c/devices/i2c-4"));
            QVERIFY(tree.adapter("0000:01:00.0", 9, "NVIDIA i2c adapter 0 at 1:00.0"));
            enumerator.rescan();
            QTRY_COMPARE(manager.devices().size(), 1);
            QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("running"));
            QCOMPARE(tree.opens.load(), 2);
            // Old pending recovery timer was superseded; waiting past 200 ms does not restart again.
            QTest::qWait(260);
            QCOMPARE(tree.opens.load(), 2);
        } else {
            manager.shutdown();
            QTest::qWait(260);
            QCOMPARE(tree.opens.load(), 1);
        }
        manager.shutdown();
    }

    void runtimeRecoveryPreservesSiblingOnSameAdapter()
    {
        Tree tree;
        QVERIFY(tree.gpu());
        QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;",
            "device.smbus.writeByteData(1, 1);",
            "device.smbus.writeByteData(2, device.colors()[0]);",
            "device.smbus.writeByteData(3, 3);",
            "return adapter.pciVendor === 0x10de;", "[0x67]"), "a.js").isEmpty());
        QVERIFY(!plugin(tree, source("return bus.readByteData(0xa0) === 0x42;",
            "device.smbus.writeByteData(1, 1);",
            "device.smbus.writeByteData(2, device.colors()[0]);",
            "device.smbus.writeByteData(3, 3);",
            "return adapter.pciVendor === 0x10de;", "[0x68]"), "b.js").isEmpty());

        struct AddressBus final : public SmbusBus {
            mutable std::mutex mutex;
            QList<Transaction> log;
            std::atomic<int> fail67Count{0};

            SmbusResult transact(int kind, int address, int command, int value = 0)
            {
                std::lock_guard<std::mutex> lock(mutex);
                log.append({kind, address, command, value, {}, QThread::currentThreadId()});
                if (address == 0x67 && fail67Count.load() > 0) {
                    --fail67Count;
                    return {false, 0, "Simulated 0x67 error"};
                }
                return {true, 0x42, {}};
            }

            SmbusResult readByteData(int address, int command) override { return transact(0, address, command); }
            SmbusResult writeByteData(int address, int command, int value) override { return transact(1, address, command, value); }
            SmbusResult writeWordData(int address, int command, int word) override { return transact(2, address, command, word); }
            SmbusResult writeBlockData(int address, int command, const QByteArray &) override { return transact(3, address, command); }
        };

        auto bus = std::make_shared<AddressBus>();
        SmbusEnumerator enumerator(tree.sys, tree.dev, [&, bus](const QString &) {
            ++tree.opens;
            return bus;
        });
        DeviceManager manager(&enumerator, {tree.temp.filePath("plugins")});
        manager.setRecoveryPolicy({30, 60}, 5000);
        manager.start();

        const auto stateOf = [&](const QString &suffix) {
            for (const auto &entry : manager.devices()) {
                const auto obj = entry.toObject();
                if (obj.value("id").toString().endsWith(suffix)) {
                    return obj;
                }
            }
            return QJsonObject{};
        };
        QTRY_COMPARE(stateOf(":0x67").value("state").toString(), QString("running"));
        QTRY_COMPARE(stateOf(":0x68").value("state").toString(), QString("running"));
        const QString id67 = stateOf(":0x67").value("id").toString();
        const QString id68 = stateOf(":0x68").value("id").toString();

        // Fail 0x67's Render and its first recovery Probe, while keeping 0x68 active.
        FailureLog failures(manager, id67);
        bus->fail67Count = 2;
        manager.setFrame(id67, {qRgb(0x11, 0, 0)});
        manager.setFrame(id68, {qRgb(0x22, 0, 0)});
        QTRY_COMPARE(failures.times.size(), 1);
        QCOMPARE(stateOf(":0x68").value("state").toString(), QString("running"));
        manager.setFrame(id68, {qRgb(0x33, 0, 0)});

        QTRY_COMPARE(stateOf(":0x67").value("state").toString(), QString("running"));
        QCOMPARE(stateOf(":0x68").value("state").toString(), QString("running"));
        manager.setFrame(id67, {qRgb(0x44, 0, 0)});
        manager.setFrame(id68, {qRgb(0x55, 0, 0)});
        QTRY_VERIFY([&] {
            std::lock_guard<std::mutex> lock(bus->mutex);
            bool saw67 = false;
            bool saw68 = false;
            for (const auto &entry : bus->log) {
                saw67 |= entry.address == 0x67 && entry.command == 2 && entry.value == 0x44;
                saw68 |= entry.address == 0x68 && entry.command == 2 && entry.value == 0x55;
            }
            return saw67 && saw68;
        }());

        // Backend was never reopened while 0x68 kept its live session on the same adapter.
        QCOMPARE(tree.opens.load(), 1);
        QList<Transaction> log68;
        int probes68 = 0;
        int shutdowns68 = 0;
        {
            std::lock_guard<std::mutex> lock(bus->mutex);
            for (const auto &entry : bus->log) {
                if (entry.address == 0x68) {
                    log68.append(entry);
                    if (entry.command == 0xa0) {
                        ++probes68;
                    }
                    if (entry.command == 3) {
                        ++shutdowns68;
                    }
                }
            }
        }
        QCOMPARE(probes68, 1);
        QCOMPARE(shutdowns68, 0);
        for (const auto &entry : log68) {
            QCOMPARE(entry.thread, log68.first().thread);
        }
        manager.shutdown();
    }
};

int runSmbusTests(int argc, char **argv)
{
    SmbusTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "smbus_tests.moc"
