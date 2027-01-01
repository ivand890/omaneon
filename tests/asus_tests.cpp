#include "pluginhost.h"
#include "smbustransport.h"
#include <QElapsedTimer>
#include <QFile>
#include <QJSEngine>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>
#include <array>
#include <chrono>
#include <mutex>

namespace {
QString pluginPath()
{
    return QFINDTESTDATA("../plugins/asus-aura-gpu.js");
}

QVariantMap adapterMetadata()
{
    return {{"name", "NVIDIA i2c adapter 0 at 1:00.0"}, {"pciVendor", 0x10de},
            {"pciDevice", 0x2504}, {"pciSubsystemVendor", 0x1043},
            {"pciSubsystemDevice", 0x8818}, {"pciClass", 0x030000}};
}

enum Kind { Read, Byte, Word, Block };

struct Transaction {
    Kind kind;
    int command;
    int value = 0;
    QByteArray bytes;
    int address = 0x67;
    qint64 nanoseconds = 0;

    bool operator==(const Transaction &other) const
    {
        return kind == other.kind && command == other.command && value == other.value
            && bytes == other.bytes && address == other.address;
    }
};

QDebug operator<<(QDebug debug, const Transaction &entry)
{
    QDebugStateSaver saver(debug);
    debug.nospace() << "Transaction(" << entry.kind << ", " << Qt::hex << entry.command
                    << ", " << entry.value << ", " << entry.bytes.toHex() << ")";
    return debug;
}

Transaction selectRegister(int address)
{
    return {Word, 0x00, ((address & 255) << 8) | (address >> 8), {}};
}

// Same injectable SmbusBus backend as smbus_tests.cpp; no file descriptor or real device is used.
class EneBus final : public SmbusBus
{
public:
    QByteArray registers = QByteArray(65536, char(0x5a));
    std::array<int, 16> signature{};
    QList<Transaction> log;
    int pointer = 0;
    int operations = 0;
    int failAt = -1;
    int transferDelayMs = 0;

    EneBus(const QByteArray &firmware = "AUMA0-E6K5-0107", int count = 2, int direct = 0)
    {
        for (int byte = 0; byte < 16; ++byte) {
            signature[byte] = byte;
        }
        registers.replace(0x1000, 16, firmware.leftJustified(16, '\0', true));
        registers[0x1c03] = char(count);
        registers[0x8020] = char(direct);
    }

    SmbusResult transact(Transaction entry)
    {
        if (transferDelayMs > 0) {
            QThread::msleep(transferDelayMs);
        }
        entry.nanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        log.append(entry);
        if (++operations == failAt) {
            return {false, 0, "Scripted ENE NACK"};
        }
        if (entry.kind == Read && entry.command >= 0xa0 && entry.command <= 0xaf) {
            return {true, signature[entry.command - 0xa0], {}};
        }
        if (entry.kind == Read && entry.command == 0x81) {
            return {true, uchar(registers[pointer]), {}};
        }
        if (entry.kind == Word && entry.command == 0x00) {
            pointer = ((entry.value & 255) << 8) | (entry.value >> 8);
            return {true, 0, {}};
        }
        if (entry.kind == Byte && entry.command == 0x01) {
            registers[pointer] = char(entry.value);
            return {true, 0, {}};
        }
        if (entry.kind == Block && entry.command == 0x03
            && pointer + entry.bytes.size() <= registers.size()) {
            registers.replace(pointer, entry.bytes.size(), entry.bytes);
            return {true, 0, {}};
        }
        return {false, 0, "Unexpected ENE operation"};
    }

    SmbusResult readByteData(int address, int command) override
    {
        return transact({Read, command, 0, {}, address});
    }

    SmbusResult writeByteData(int address, int command, int value) override
    {
        return transact({Byte, command, value, {}, address});
    }

    SmbusResult writeWordData(int address, int command, int word) override
    {
        return transact({Word, command, word, {}, address});
    }

    SmbusResult writeBlockData(int address, int command, const QByteArray &bytes) override
    {
        return transact({Block, command, 0, bytes, address});
    }
};

std::shared_ptr<SmbusAdapter> fakeAdapter(const std::shared_ptr<EneBus> &bus)
{
    auto adapter = std::make_shared<SmbusAdapter>();
    adapter->bus = bus;
    return adapter;
}

struct Session {
    std::shared_ptr<EneBus> bus;
    SmbusTransport transport;
    PluginHost host;

    Session(const QByteArray &firmware = "AUMA0-E6K5-0107", int count = 2, int direct = 0)
        : bus(std::make_shared<EneBus>(firmware, count, direct)),
          transport(fakeAdapter(bus), 0x67)
    {
    }

    bool load(const QString &path = pluginPath())
    {
        bool accepted = false;
        if (!host.load(path) || !host.matchAdapter(adapterMetadata(), &accepted) || !accepted) {
            return false;
        }
        host.attachTransport(&transport);
        return true;
    }

    bool start()
    {
        return load() && host.probeSmbus() && host.initialize();
    }
};

QJSValue module(PluginHost &host, const QString &path = pluginPath())
{
    // Exercise plugin guards even when the host has already suppressed further lifecycle calls.
    return host.findChild<QJSEngine *>()->importModule(path);
}

QList<Transaction> identificationLog(bool config = true, bool direct = true)
{
    QList<Transaction> log;
    for (int byte = 0; byte < 16; ++byte) {
        log.append({Read, 0xa0 + byte, 0, {}});
    }
    for (int byte = 0; byte < 16; ++byte) {
        log.append(selectRegister(0x1000 + byte));
        log.append({Read, 0x81, 0, {}});
    }
    if (config) {
        for (int byte = 0; byte < 64; ++byte) {
            log.append(selectRegister(0x1c00 + byte));
            log.append({Read, 0x81, 0, {}});
        }
    }
    if (direct) {
        log.append(selectRegister(0x8020));
        log.append({Read, 0x81, 0, {}});
    }
    return log;
}

QList<Transaction> frameLog(const QList<QRgb> &colors)
{
    QList<Transaction> log;
    for (int led = 0; led < colors.size(); ++led) {
        log.append(selectRegister(0x8100 + 3 * led));
        QByteArray bytes;
        bytes.append(char(qRed(colors[led])));
        bytes.append(char(qBlue(colors[led])));
        bytes.append(char(qGreen(colors[led])));
        log.append({Block, 0x03, 0, bytes});
    }
    return log;
}

void checkWriteAllowList(const QList<Transaction> &log, int count, bool pointerReadsOnly = false)
{
    int pointer = -1;
    bool pending = false;
    bool applyArmed = false;
    for (const auto &entry : log) {
        QCOMPARE(entry.address, 0x67);
        if (entry.kind == Word) {
            QCOMPARE(entry.command, 0x00);
            QVERIFY(entry.value >= 0 && entry.value <= 65535);
            pointer = ((entry.value & 255) << 8) | (entry.value >> 8);
            const bool readRange = (pointer >= 0x1000 && pointer <= 0x100f)
                || (pointer >= 0x1c00 && pointer <= 0x1c3f) || pointer == 0x8020;
            const bool colors = pointer >= 0x8100 && pointer + 2 < 0x8100 + 3 * count
                && (pointer - 0x8100) % 3 == 0;
            const bool apply = !pointerReadsOnly && applyArmed && pointer == 0x80a0;
            QVERIFY(readRange || (!pointerReadsOnly && colors) || apply);
            if (applyArmed) {
                QVERIFY(apply);
            }
            QVERIFY(pointer < 0x8160);
            pending = true;
        } else if (entry.kind == Read) {
            if (entry.command == 0x81) {
                QVERIFY(pending);
                QVERIFY((pointer >= 0x1000 && pointer <= 0x100f)
                        || (pointer >= 0x1c00 && pointer <= 0x1c3f) || pointer == 0x8020);
                pending = false;
            } else {
                QVERIFY(entry.command >= 0xa0 && entry.command <= 0xaf);
            }
        } else {
            QVERIFY(!pointerReadsOnly);
            QVERIFY(pending);
            if (entry.kind == Byte) {
                QCOMPARE(entry.command, 0x01);
                QVERIFY(entry.value != 0xaa);
                if (pointer == 0x80a0) {
                    QVERIFY(applyArmed);
                    QCOMPARE(entry.value, 1);
                    applyArmed = false;
                } else {
                    QCOMPARE(pointer, 0x8020);
                    QVERIFY(entry.value == 0 || entry.value == 1);
                    applyArmed = true;
                }
            } else {
                QCOMPARE(entry.kind, Block);
                QCOMPARE(entry.command, 0x03);
                QCOMPARE(entry.bytes.size(), 3);
                QVERIFY(pointer >= 0x8100 && pointer + 2 < 0x8100 + 3 * count);
                QVERIFY(pointer + 2 < 0x8160);
                QCOMPARE((pointer - 0x8100) % 3, 0);
            }
            pending = false;
        }
    }
}

QString instrumentedPlugin(QTemporaryDir &temp, const QByteArray &before = {},
                           const QByteArray &after = {})
{
    QFile original(pluginPath());
    if (!original.open(QIODevice::ReadOnly)) {
        return {};
    }
    auto source = original.readAll();
    const QByteArray pointerCall = "    busOperation(\"pointer\", 0x80a0);";
    if (source.count(pointerCall) != 1) {
        return {};
    }
    source.replace(pointerCall, before + pointerCall + after);
    if (!before.isEmpty()) {
        source.replace("        stage = \"takeover\";", R"JS(
        let rejected = false;
        try {
            busOperation("pointer", 0x80a0);
        } catch (error) {
            rejected = true;
        }
        if (!rejected) {
            throw Error("Config stage accepted apply");
        }
        stage = "takeover";
)JS");
        source.replace("    busOperation(\"byte\", 0x01);", R"JS(
    busOperation("byte", 0x01);
    reject("pointer", 0x80a0);
    reject("byte", 0x01);
)JS");
    }
    // Test-only entry points let us attack the internal gate without widening the installed API.
    source += "\nexport function TestOperation(op, value) { return busOperation(op, value); }\n";
    QFile copy(temp.filePath("guard-test.js"));
    if (!copy.open(QIODevice::WriteOnly) || copy.write(source) != source.size()) {
        return {};
    }
    return copy.fileName();
}
}

class AsusTests : public QObject
{
    Q_OBJECT
private slots:
    void metadataAndAdapterMatrix()
    {
        PluginHost host;
        QVERIFY(host.load(pluginPath()));
        QCOMPARE(host.metadata().type, QString("smbus"));
        QCOMPARE(host.metadata().publisher, QString("Omaneon"));
        QCOMPARE(host.metadata().addresses, QList<int>{0x67});
        QCOMPARE(host.metadata().parameters.size(), 1);
        const auto rate = host.metadata().parameters.first();
        QCOMPARE(rate.value("property").toString(), QString("updatesPerSecond"));
        QCOMPARE(rate.value("label").toString(), QString("Updates per second"));
        QCOMPARE(rate.value("type").toString(), QString("number"));
        QCOMPARE(rate.value("default").toInt(), 2);
        QCOMPARE(rate.value("min").toInt(), 1);
        QCOMPARE(rate.value("max").toInt(), 30);
        QCOMPARE(rate.value("step").toInt(), 1);
        const QList<QVariantMap> rejected{
            {{"pciVendor", 0x1002}}, {{"pciVendor", 0x8086}},
            {{"pciSubsystemVendor", 0x1462}}, {{"pciClass", 0x0c0500}},
            {{"pciClass", 0x040000}}, {{"pciClass", 0x0300000}},
            {{"name", "SMBus I801 adapter at 0000:00:1f.4"}},
            {{"name", "Intel i915 gmbus"}}, {{"name", "Other NVIDIA i2c adapter"}},
            {{"name", "nvidia i2c adapter 0 at 1:00.0"}}, {{"pciClass", 3.5}}
        };
        for (const auto &changes : rejected) {
            auto adapter = adapterMetadata();
            for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
                adapter[it.key()] = it.value();
            }
            bool accepted = true;
            QVERIFY(host.matchAdapter(adapter, &accepted));
            QVERIFY(!accepted);
        }
        for (int klass : {0x030000, 0x030200, 0x038000, 0x03ffff}) {
            auto adapter = adapterMetadata();
            adapter["pciClass"] = klass;
            // Scope is all ASUS NVIDIA display devices, without a guessed GPU product table.
            adapter["pciDevice"] = 0x1234;
            adapter["pciSubsystemDevice"] = 0x5678;
            bool accepted = false;
            QVERIFY(host.matchAdapter(adapter, &accepted));
            QVERIFY(accepted);
        }
        bool accepted = true;
        QVERIFY(host.matchAdapter({}, &accepted));
        QVERIFY(!accepted);
    }

    void probeSignature_data()
    {
        QTest::addColumn<int>("badByte");
        QTest::newRow("complete signature") << -1;
        for (int byte = 0; byte < 16; ++byte) {
            QTest::newRow(qPrintable(QString("mismatch %1").arg(byte))) << byte;
        }
    }

    void probeSignature()
    {
        QFETCH(int, badByte);
        Session session;
        QVERIFY(session.load());
        if (badByte >= 0) {
            session.bus->signature[badByte] ^= 0xff;
        }
        QCOMPARE(session.host.probeSmbus(), badByte == -1);
        QCOMPARE(session.bus->log.size(), badByte < 0 ? 16 : badByte + 1);
        for (int index = 0; index < session.bus->log.size(); ++index) {
            QCOMPARE(session.bus->log[index], (Transaction{Read, 0xa0 + index, 0, {}}));
        }
    }

    void probeNackStops()
    {
        Session session;
        QVERIFY(session.load());
        session.bus->failAt = 8;
        QVERIFY(!session.host.probeSmbus());
        QCOMPARE(session.bus->log.size(), 8);
        for (const auto &entry : session.bus->log) {
            QCOMPARE(entry.kind, Read);
        }
        QVERIFY(!session.host.probeSmbus());
        QCOMPARE(session.bus->log.size(), 8);
    }

    void initializeRefusal_data()
    {
        QTest::addColumn<QByteArray>("firmware");
        QTest::addColumn<int>("count");
        QTest::addColumn<int>("direct");
        QTest::addColumn<int>("readStage");
        for (const auto &name : {"AUMA0-E6K5-9999", "Unknown", "Micron", "LED-0116",
                                 "AUMA0-E6K5-0104", "DIMM_LED-0102", "AUDA0-E6K5-0101",
                                 "AUMA0-E6K5-0107X", " AUMA0-E6K5-0107"}) {
            QTest::newRow(name) << QByteArray(name) << 2 << 0 << 0;
        }
        auto noisy = QByteArray("AUMA0-E6K5-0107");
        noisy.append(char(0xff));
        QTest::newRow("non ASCII padding") << noisy << 2 << 0 << 0;
        QTest::newRow("NUL followed by garbage")
            << QByteArray("LED-0116\0garbage", 16) << 2 << 0 << 0;
        QTest::newRow("zero LEDs") << QByteArray("AUMA0-E6K5-0107") << 0 << 0 << 1;
        QTest::newRow("thirty-three LEDs") << QByteArray("AUMA0-E6K5-0107") << 33 << 0 << 1;
        QTest::newRow("invalid direct flag") << QByteArray("AUMA0-E6K5-0107") << 2 << 2 << 2;
    }

    void initializeRefusal()
    {
        QFETCH(QByteArray, firmware);
        QFETCH(int, count);
        QFETCH(int, direct);
        QFETCH(int, readStage);
        Session session(firmware, count, direct);
        const auto before = session.bus->registers;
        QSignalSpy messages(&session.host, &PluginHost::messageLogged);
        QVERIFY(session.load());
        QVERIFY(session.host.probeSmbus());
        QVERIFY(!session.host.initialize());
        QVERIFY(session.host.failed());
        QCOMPARE(session.bus->log, identificationLog(readStage >= 1, readStage >= 2));
        checkWriteAllowList(session.bus->log, count, true);
        QCOMPARE(session.bus->registers, before);
        const auto operations = session.bus->log.size();
        session.host.shutdown(false);
        QVERIFY(messages.last()[0].toString().contains("restoration not written"));
        QVERIFY(!module(session.host).property("Shutdown").call({false}).isError());
        QVERIFY(!module(session.host).property("Render").call().isError());
        QCOMPARE(session.bus->log.size(), operations);
    }

    void initializeVariants_data()
    {
        QTest::addColumn<QByteArray>("firmware");
        QTest::addColumn<int>("count");
        for (const auto &suffix : {"0107", "0008", "1107", "1110", "1111", "1113"}) {
            for (char padding : {'\0', ' '}) {
                QTest::newRow(qPrintable(QString("%1-%2").arg(suffix).arg(int(padding))))
                    << (QByteArray("AUMA0-E6K5-") + suffix + padding) << 2;
            }
        }
        QTest::newRow("one LED") << QByteArray("AUMA0-E6K5-0107") << 1;
        QTest::newRow("nineteen LEDs") << QByteArray("AUMA0-E6K5-0107") << 19;
        QTest::newRow("thirty-two LEDs") << QByteArray("AUMA0-E6K5-0107") << 32;
    }

    void initializeVariants()
    {
        QFETCH(QByteArray, firmware);
        QFETCH(int, count);
        Session session(firmware, count);
        QSignalSpy messages(&session.host, &PluginHost::messageLogged);
        QVERIFY2(session.start(), qPrintable(session.host.error()));
        auto expected = identificationLog();
        expected.append(selectRegister(0x8020));
        expected.append({Byte, 0x01, 1, {}});
        expected.append(selectRegister(0x80a0));
        expected.append({Byte, 0x01, 1, {}});
        QCOMPARE(session.bus->log, expected);
        QCOMPARE(session.host.metadata().size, QSize(count, 1));
        QCOMPARE(session.host.metadata().ledNames.size(), count);
        QCOMPARE(session.host.metadata().ledNames.first(), QString("GPU LED 1"));
        QCOMPARE(session.host.metadata().ledNames.last(), QString("GPU LED %1").arg(count));
        for (int led = 0; led < count; ++led) {
            QCOMPARE(session.host.metadata().ledPositions[led], QPoint(led, 0));
        }
        QCOMPARE(messages.size(), 4);
        QVERIFY(messages[0][0].toString().contains(adapterMetadata()["name"].toString()));
        QVERIFY(messages[1][0].toString().contains(QString::fromLatin1(firmware.left(15))));
        QVERIFY(messages[2][0].toString().endsWith(QString::number(count)));
        QVERIFY(messages[3][0].toString().endsWith("0x00"));
        checkWriteAllowList(session.bus->log, count);
        QVERIFY(session.host.shutdown(false));
    }

    void workedFrameAndDeltas()
    {
        Session session;
        QVERIFY(session.start());
        // Exercise consecutive bus sequences independently of the default pacing.
        QVERIFY(session.host.setProperty("updatesPerSecond", 30));
        QSignalSpy messages(&session.host, &PluginHost::messageLogged);
        session.bus->log.clear();
        QList<QRgb> colors{qRgb(0x10, 0x20, 0x30), qRgb(0xaa, 0xbb, 0xcc)};
        QVERIFY(session.host.renderFrame(colors));
        const QList<Transaction> expected{
            {Word, 0, 0x0081, {}}, {Block, 3, 0, QByteArray::fromHex("103020")},
            {Word, 0, 0x0381, {}}, {Block, 3, 0, QByteArray::fromHex("aaccbb")}
        };
        QCOMPARE(session.bus->log, expected);
        QCOMPARE(session.bus->registers.mid(0x8100, 6), QByteArray::fromHex("103020aaccbb"));
        session.bus->log.clear();
        QVERIFY(session.host.renderFrame(colors));
        QVERIFY(session.bus->log.isEmpty());
        colors[1] = qRgb(1, 2, 3);
        QVERIFY(session.host.renderFrame(colors));
        QCOMPARE(session.bus->log, (QList<Transaction>{
            {Word, 0, 0x0381, {}}, {Block, 3, 0, QByteArray::fromHex("010302")}}));
        QVERIFY(messages.isEmpty());
        QVERIFY(session.host.shutdown(false));
    }

    void periodicRefreshDespiteDeltas()
    {
        Session session;
        QVERIFY(session.start());
        // Exercise consecutive bus sequences independently of the default pacing.
        QVERIFY(session.host.setProperty("updatesPerSecond", 30));
        QList<QRgb> colors{qRgb(1, 2, 3), qRgb(4, 5, 6)};
        QVERIFY(session.host.renderFrame(colors));
        for (int frame = 1; frame < 60; ++frame) {
            session.bus->log.clear();
            if (frame % 2 == 0) {
                colors[0] = qRgb(frame * 3, 2, 3);
            }
            QVERIFY(session.host.renderFrame(colors));
            QCOMPARE(session.bus->log.size(), frame % 2 == 0 ? 2 : 0);
        }
        // Simulate an external bank reset. Even repeated deltas cannot postpone the full refresh.
        session.bus->registers.replace(0x8100, 6, QByteArray(6, '\0'));
        session.bus->log.clear();
        QVERIFY(session.host.renderFrame(colors));
        QCOMPARE(session.bus->log, frameLog(colors));
        for (int frame = 1; frame < 60; ++frame) {
            session.bus->log.clear();
            QVERIFY(session.host.renderFrame(colors));
            QVERIFY(session.bus->log.isEmpty());
        }
        QVERIFY(session.host.renderFrame(colors));
        QCOMPARE(session.bus->log, frameLog(colors));
        QVERIFY(session.host.shutdown(false));
    }

    void updateCadence_data()
    {
        QTest::addColumn<int>("rate");
        for (int rate = 1; rate <= 30; ++rate) {
            QTest::newRow(qPrintable(QString::number(rate))) << rate;
        }
    }

    void updateCadence()
    {
        QFETCH(int, rate);
        Session session("AUMA0-E6K5-0107", 1);
        QVERIFY(session.start());
        QVERIFY(session.host.setProperty("updatesPerSecond", rate));
        QList<int> sent;
        for (int frame = 0; frame < 300; ++frame) {
            session.bus->log.clear();
            QVERIFY(session.host.renderFrame({qRgb((frame * 7) % 256, 40, 90)}));
            sent.append(session.bus->log.size() / 2);
            if (!session.bus->log.isEmpty()) {
                QCOMPARE(session.bus->log, frameLog({qRgb((frame * 7) % 256, 40, 90)}));
            }
            if (frame >= 29) {
                int passes = 0;
                for (int i = frame - 29; i <= frame; ++i) {
                    passes += sent[i];
                }
                QCOMPARE(passes, rate);
            }
        }
        QCOMPARE(sent.first(), 1);
    }

    void runtimeCadenceChange()
    {
        Session session;
        QVERIFY(session.start());
        for (const QVariant &bad : {QVariant(0), QVariant(31), QVariant(1.5),
                                    QVariant("10"), QVariant(true)}) {
            QVERIFY(!session.host.setProperty("updatesPerSecond", bad));
        }
        session.bus->log.clear();
        const QList<QRgb> first(2, qRgb(10, 20, 30));
        QVERIFY(session.host.renderFrame(first));
        QCOMPARE(session.bus->log, frameLog(first)); // First call bypasses the configured wait.
        session.bus->log.clear();
        const QList<QRgb> latest(2, qRgb(80, 90, 100));
        QVERIFY(session.host.renderFrame(latest));
        QVERIFY(session.bus->log.isEmpty());
        QVERIFY(session.host.setProperty("updatesPerSecond", 30));
        QVERIFY(session.host.renderFrame(latest));
        QCOMPARE(session.bus->log, frameLog(latest));
        session.bus->log.clear();
        QVERIFY(session.host.setProperty("updatesPerSecond", 1));
        for (int call = 1; call <= 29; ++call) {
            session.bus->log.clear();
            QVERIFY(session.host.renderFrame(first));
            QCOMPARE(session.bus->log, call == 28 ? frameLog(first) : QList<Transaction>{});
        }
        session.bus->log.clear();
        QVERIFY(session.host.setProperty("updatesPerSecond", 10));
        const QList<QRgb> changed(2, qRgb(100, 110, 120));
        for (int call = 1; call <= 3; ++call) {
            QVERIFY(session.host.renderFrame(changed));
            QCOMPARE(session.bus->log, call == 3 ? frameLog(changed) : QList<Transaction>{});
        }
        QVERIFY(session.host.shutdown(false));
    }

    void perceptualThreshold_data()
    {
        QTest::addColumn<int>("delta");
        QTest::newRow("one") << 1;
        QTest::newRow("two") << 2;
        QTest::newRow("three") << 3;
    }

    void perceptualThreshold()
    {
        QFETCH(int, delta);
        Session session;
        QVERIFY(session.start());
        QVERIFY(session.host.setProperty("updatesPerSecond", 10));
        const QList<QRgb> first(2, qRgb(100, 100, 100));
        QVERIFY(session.host.renderFrame(first));
        session.bus->log.clear();
        auto target = first;
        target[1] = qRgb(100, 100 + delta, 100);
        const int due = delta > 2 ? 3 : 15;
        for (int call = 1; call <= due; ++call) {
            QVERIFY(session.host.renderFrame(target));
            if (call < due) {
                QVERIFY(session.bus->log.isEmpty());
            }
        }
        const auto expected = frameLog(target).last(2);
        QCOMPARE(session.bus->log, expected);
        session.bus->log.clear();
        for (int call = 0; call < 15; ++call) {
            QVERIFY(session.host.renderFrame(target));
            QVERIFY(session.bus->log.isEmpty());
        }
        QVERIFY(session.host.shutdown(false));
    }

    void accumulatedDeltasAndExactBlack()
    {
        Session session;
        QVERIFY(session.start());
        QVERIFY(session.host.setProperty("updatesPerSecond", 30));
        QList<QRgb> colors(2, qRgb(10, 10, 10));
        QVERIFY(session.host.renderFrame(colors));
        session.bus->log.clear();
        for (int delta = 1; delta <= 3; ++delta) {
            colors[0] = qRgb(10 + delta, 10, 10);
            colors[1] = qRgb(11, 10, 10);
            QVERIFY(session.host.renderFrame(colors));
            if (delta < 3) {
                QVERIFY(session.bus->log.isEmpty());
            }
        }
        QCOMPARE(session.bus->log, frameLog(colors).first(2));
        colors.fill(qRgb(1, 2, 1));
        QVERIFY(session.host.renderFrame(colors));
        session.bus->log.clear();
        colors.fill(qRgb(0, 0, 0));
        for (int call = 1; call <= 15; ++call) {
            QVERIFY(session.host.renderFrame(colors));
            if (call < 15) {
                QVERIFY(session.bus->log.isEmpty());
            }
        }
        QCOMPARE(session.bus->log, frameLog(colors));
        QVERIFY(session.host.shutdown(false));
    }

    void unstableSmallDeltasSettleOnlyOnAllowedPass()
    {
        Session session;
        QVERIFY(session.start());
        QVERIFY(session.host.setProperty("updatesPerSecond", 1));
        QList<QRgb> colors(2, qRgb(100, 100, 100));
        QVERIFY(session.host.renderFrame(colors));
        session.bus->log.clear();
        for (int call = 1; call <= 30; ++call) {
            colors.fill(qRgb(100 + call % 2, 100, 100));
            QVERIFY(session.host.renderFrame(colors));
            QVERIFY(session.bus->log.isEmpty());
        }
        colors.fill(qRgb(102, 100, 100));
        for (int call = 1; call <= 30; ++call) {
            QVERIFY(session.host.renderFrame(colors));
            if (call < 30) {
                QVERIFY(session.bus->log.isEmpty());
            }
        }
        QCOMPARE(session.bus->log, frameLog(colors));
        QVERIFY(session.host.shutdown(false));
    }

    void periodicRefreshAtEachRate_data()
    {
        updateCadence_data();
    }

    void periodicRefreshAtEachRate()
    {
        QFETCH(int, rate);
        Session session;
        QVERIFY(session.start());
        QVERIFY(session.host.setProperty("updatesPerSecond", rate));
        QList<QRgb> colors{qRgb(10, 20, 30), qRgb(40, 50, 60)};
        QVERIFY(session.host.renderFrame(colors));
        for (int call = 1; call <= 120; ++call) {
            session.bus->log.clear();
            // Keep LED 1 unchanged, proving LED 0's writes cannot postpone its refresh.
            colors[0] = qRgb((call * 7) % 256, 20, 30);
            QVERIFY(session.host.renderFrame(colors));
            if (call % 60 == 0) {
                QCOMPARE(session.bus->log, frameLog(colors));
            } else if ((call * rate) / 30 != ((call - 1) * rate) / 30) {
                QCOMPARE(session.bus->log, frameLog(colors).first(2));
            } else {
                QVERIFY(session.bus->log.isEmpty());
            }
        }
        QVERIFY(session.host.shutdown(false));
    }

    void frameFailure_data()
    {
        QTest::addColumn<int>("failAt");
        for (int operation = 1; operation <= 4; ++operation) {
            QTest::newRow(qPrintable(QString("NACK transaction %1").arg(operation))) << operation;
        }
    }

    void frameFailure()
    {
        QFETCH(int, failAt);
        Session session;
        QVERIFY(session.start());
        // Exercise consecutive bus sequences independently of the default pacing.
        QVERIFY(session.host.setProperty("updatesPerSecond", 30));
        const QList<QRgb> colors{qRgb(1, 2, 3), qRgb(4, 5, 6)};
        QVERIFY(session.host.renderFrame(colors));
        session.bus->log.clear();
        session.bus->failAt = session.bus->operations + failAt;
        const QList<QRgb> changed{qRgb(7, 8, 9), qRgb(10, 11, 12)};
        QVERIFY(!session.host.renderFrame(changed));
        QVERIFY(session.host.failed());
        QCOMPARE(session.bus->log, frameLog(changed).first(failAt));
        checkWriteAllowList(session.bus->log, 2);
        QVERIFY(!session.host.renderFrame(changed));
        session.host.shutdown(false);
        QVERIFY(!module(session.host).property("Render").call().isError());
        QVERIFY(!module(session.host).property("Shutdown").call({false}).isError());
        QCOMPARE(session.bus->log.size(), failAt);

        // Failure is terminal by policy. Recovery requires fresh identification, never an in-session retry.
        Session recovered;
        recovered.bus->registers = session.bus->registers;
        QVERIFY(recovered.start());
        recovered.bus->log.clear();
        QVERIFY(recovered.host.renderFrame(changed));
        QCOMPARE(recovered.bus->log, frameLog(changed));
        QVERIFY(recovered.host.shutdown(false));
    }

    void initializeBusFailure_data()
    {
        QTest::addColumn<int>("failAt");
        for (int operation : {17, 18, 47, 48, 49, 50, 175, 176, 177, 178, 179, 180, 181, 182}) {
            QTest::newRow(qPrintable(QString("NACK transaction %1").arg(operation))) << operation;
        }
    }

    void initializeBusFailure()
    {
        QFETCH(int, failAt);
        Session session;
        QTemporaryDir temp;
        const auto path = instrumentedPlugin(temp);
        QVERIFY(!path.isEmpty());
        QVERIFY(session.load(path));
        QVERIFY(session.host.probeSmbus());
        session.bus->failAt = failAt;
        QVERIFY(!session.host.initialize());
        QVERIFY(session.host.failed());
        QCOMPARE(session.bus->log.size(), failAt);
        checkWriteAllowList(session.bus->log, 2);
        const auto gate = module(session.host, path).property("TestOperation");
        QVERIFY(gate.call({"pointer", 0x80a0}).isError());
        QVERIFY(gate.call({"byte", 1}).isError());
        QVERIFY(gate.call({"byte", 0xaa}).isError());
        session.host.shutdown(false);
        QVERIFY(!module(session.host, path).property("Shutdown").call({false}).isError());
        QVERIFY(!module(session.host, path).property("Render").call().isError());
        QCOMPARE(session.bus->log.size(), failAt);
    }

    void shutdownRestoration_data()
    {
        QTest::addColumn<int>("direct");
        QTest::addColumn<bool>("suspending");
        QTest::newRow("original zero") << 0 << false;
        QTest::newRow("original one") << 1 << false;
        QTest::newRow("suspend zero") << 0 << true;
        QTest::newRow("suspend one") << 1 << true;
    }

    void shutdownRestoration()
    {
        QFETCH(int, direct);
        QFETCH(bool, suspending);
        Session session("AUMA0-E6K5-0107", 2, direct);
        QSignalSpy messages(&session.host, &PluginHost::messageLogged);
        QVERIFY(session.start());
        QVERIFY(messages[3][0].toString().endsWith(direct == 0 ? "0x00" : "0x01"));
        QVERIFY(session.host.renderFrame({qRgb(1, 2, 3), qRgb(4, 5, 6)}));
        session.bus->log.clear();
        QVERIFY(session.host.shutdown(suspending));
        QCOMPARE(session.bus->log, (QList<Transaction>{
            selectRegister(0x8020), {Byte, 1, direct, {}},
            selectRegister(0x80a0), {Byte, 1, 1, {}}}));
        QCOMPARE(uchar(session.bus->registers[0x8020]), direct);
        QVERIFY(messages.last()[0].toString().contains("restoration written"));
        QVERIFY(!module(session.host).property("Shutdown").call({suspending}).isError());
        QVERIFY(!module(session.host).property("Render").call().isError());
        QCOMPARE(session.bus->log.size(), 4);
    }

    void shutdownBusFailure_data()
    {
        QTest::addColumn<int>("failAt");
        QTest::newRow("pointer NACK") << 1;
        QTest::newRow("data NACK") << 2;
        QTest::newRow("apply pointer NACK") << 3;
        QTest::newRow("apply data NACK") << 4;
    }

    void shutdownBusFailure()
    {
        QFETCH(int, failAt);
        Session session;
        QVERIFY(session.start());
        QSignalSpy messages(&session.host, &PluginHost::messageLogged);
        session.bus->log.clear();
        session.bus->failAt = session.bus->operations + failAt;
        QVERIFY(!session.host.shutdown(false));
        QCOMPARE(session.bus->log.size(), failAt);
        const auto diagnostic = messages.last()[0].toString();
        if (failAt <= 2) {
            QVERIFY(diagnostic.contains("restoration not written"));
        } else {
            QVERIFY(diagnostic.contains("exit apply failed"));
            QVERIFY(diagnostic.contains("may stay on its last colors until the next power cycle"));
            QCOMPARE(uchar(session.bus->registers[0x8020]), 0);
        }
        QVERIFY(!module(session.host).property("Shutdown").call({false}).isError());
        QCOMPARE(session.bus->log.size(), failAt);
    }

    void randomizedSessionAllowList()
    {
        Session session("AUMA0-E6K5-0008", 32);
        const auto before = session.bus->registers;
        QVERIFY(session.start());
        QRandomGenerator random(0x10438818);
        QList<QRgb> colors(32, qRgb(0, 0, 0));
        for (int frame = 0; frame < 2000; ++frame) {
            if (random.bounded(4) != 0) {
                colors[random.bounded(32)] = qRgb(random.bounded(256), random.bounded(256),
                                                   random.bounded(256));
            }
            QVERIFY2(session.host.renderFrame(colors), qPrintable(session.host.error()));
        }
        QVERIFY(session.host.shutdown(false));
        checkWriteAllowList(session.bus->log, 32);
        // Besides the explicitly authorized control flag and bank, every byte stays untouched.
        auto after = session.bus->registers;
        after.replace(0x8100, 96, before.mid(0x8100, 96));
        after[0x80a0] = before[0x80a0];
        QCOMPARE(after, before);
        QVERIFY(session.bus->log.size() > 3000);
        QCOMPARE(session.bus->log.count(selectRegister(0x80a0)), 2);
        QCOMPARE(session.bus->log.count(Transaction{Byte, 0x01, 1, {}}), 3);
    }

    void gateRejectsUndocumentedOperations()
    {
        QTemporaryDir temp;
        const auto path = instrumentedPlugin(temp);
        QVERIFY(!path.isEmpty());
        Session session;
        QVERIFY(session.load(path));
        const auto gate = module(session.host, path).property("TestOperation");
        const auto reject = [&](const QString &operation, const QJSValue &value = QJSValue()) {
            const auto before = session.bus->log.size();
            const auto result = gate.call({operation, value});
            QVERIFY2(result.isError(), qPrintable(operation));
            QCOMPARE(session.bus->log.size(), before);
        };
        reject("pointer", 0x1000);
        reject("pointer", 0x80a0);
        reject("byte", 1);
        reject("read");
        QVERIFY(session.host.probeSmbus());
        for (int address : {0x0fff, 0x1010, 0x1030, 0x1c00, 0x8020, 0x80a0, 0x8100}) {
            reject("pointer", address);
        }
        reject("byte", 1);
        QVERIFY(session.host.initialize());
        for (int address : {0x8021, 0x8022, 0x8023, 0x802f, 0x80a0, 0x80f8, 0x80f9,
                            0x8160, 0x8106, 0x8101, 0x1000, 0x1c00, 0x10000, -1}) {
            reject("pointer", address);
        }
        reject("read");
        reject("pointer", 0x8020);
        reject("byte", 2);
        reject("byte", 0xaa);
        auto *engine = session.host.findChild<QJSEngine *>();
        reject("block", engine->toScriptValue(QList<int>{1, 2, 3}));
        QVERIFY(!gate.call({"pointer", 0x8103}).isError());
        reject("byte", 0);
        for (const auto &bytes : {QList<int>{1, 2}, QList<int>{1, 2, 3, 4}, QList<int>{1, 2, 256}}) {
            reject("block", engine->toScriptValue(bytes));
        }
        QVERIFY(session.host.shutdown(false));
        reject("pointer", 0x8020);
        reject("pointer", 0x8100);
        reject("pointer", 0x80a0);
    }

    void transitionGateIsOneShot()
    {
        QTemporaryDir temp;
        // Inject attacks at both legitimate apply sites, exercising the shipped gate verbatim.
        const QByteArray before = R"JS(
    const reject = (op, value) => {
        let rejected = false;
        try {
            busOperation(op, value);
        } catch (error) {
            rejected = true;
        }
        if (!rejected) {
            throw Error("Gate accepted forbidden apply operation");
        }
    };
    for (const address of [0x8020, 0x8100, 0x8160, 0x1000, 0x1c00]) {
        reject("pointer", address);
    }
    reject("read");
    reject("signature", 0xa0);
    reject("byte", 1);
    reject("block", [1, 2, 3]);
)JS";
        const QByteArray after = R"JS(
    reject("pointer", 0x80a0);
    for (let value = 0; value <= 255; ++value) {
        if (value !== 1) {
            reject("byte", value);
        }
    }
    for (const value of [-1, 256, 1.5, "1", true, null, undefined]) {
        reject("byte", value);
    }
    reject("read");
    reject("block", [1, 2, 3]);
)JS";
        const auto path = instrumentedPlugin(temp, before, after);
        QVERIFY(!path.isEmpty());
        Session session;
        QVERIFY(session.load(path));
        QVERIFY(session.host.probeSmbus());
        QVERIFY2(session.host.initialize(), qPrintable(session.host.error()));
        for (int frame = 0; frame < 125; ++frame) {
            QVERIFY(session.host.renderFrame({qRgb(frame, 2, 3), qRgb(4, 5, frame)}));
        }
        QVERIFY2(session.host.shutdown(false), qPrintable(session.host.error()));
        checkWriteAllowList(session.bus->log, 2);
        QCOMPARE(session.bus->log.count(selectRegister(0x80a0)), 2);
        QCOMPARE(session.bus->log.count(Transaction{Byte, 1, 1, {}}), 3);
        const auto gate = module(session.host, path).property("TestOperation");
        const auto operations = session.bus->log.size();
        QVERIFY(gate.call({"pointer", 0x80a0}).isError());
        QVERIFY(gate.call({"byte", 0xaa}).isError());
        QCOMPARE(session.bus->log.size(), operations);
    }

    void renderTiming_data()
    {
        QTest::addColumn<int>("count");
        QTest::newRow("owner's nineteen LEDs") << 19;
        QTest::newRow("maximum thirty-two LEDs") << 32;
    }

    void renderTiming()
    {
        QFETCH(int, count);
        Session session("AUMA0-E6K5-0107", count);
        QVERIFY(session.start());
        session.bus->log.clear();
        QElapsedTimer timer;
        timer.start();
        QVERIFY(session.host.renderFrame(QList<QRgb>(count, qRgb(1, 2, 3))));
        const auto elapsed = timer.nsecsElapsed();
        QCOMPARE(session.bus->log, frameLog(QList<QRgb>(count, qRgb(1, 2, 3))));
        QCOMPARE(session.bus->log[2 * (count - 1)], selectRegister(0x8100 + 3 * (count - 1)));
        if (count == 32) {
            QCOMPARE(session.bus->log[62], selectRegister(0x815d));
        }
        checkWriteAllowList(session.bus->log, count);
        QVERIFY(elapsed >= count * 900000);
        for (int led = 0; led < count; ++led) {
            const auto delay = session.bus->log[2 * led + 1].nanoseconds
                - session.bus->log[2 * led].nanoseconds;
            QVERIFY(delay >= 900000);
        }
        qInfo() << "ASUS fake-bus" << count << "LED Render:" << elapsed / 1000000.0 << "ms";
        QVERIFY(session.host.shutdown(false));
    }

    void slowBusRender()
    {
        // Each transfer stays well within the 250 ms per-operation limit, but 38 transfers
        // in one Render call (19 LEDs * 2 * 40 ms) exceeds the 1000 ms budget without splitting.
        Session session("AUMA0-E6K5-0107", 19);
        QVERIFY2(session.start(), qPrintable(session.host.error()));
        session.bus->log.clear();
        session.bus->transferDelayMs = 40;
        const QList<QRgb> first(19, qRgb(0x10, 0x20, 0x30));
        bool pending = false;
        int calls = 0;
        do {
            const auto before = session.bus->log.size();
            QVERIFY2(session.host.renderFrame(first, &pending), qPrintable(session.host.error()));
            const auto written = session.bus->log.size() - before;
            QVERIFY(written > 0 && written <= 8 && written % 2 == 0);
            QCOMPARE(pending, session.bus->log.size() < 38);
            QVERIFY(++calls <= 19);
        } while (pending);
        QVERIFY(calls >= 5);
        QCOMPARE(session.bus->log, frameLog(first));
        QCOMPARE(session.bus->registers.mid(0x8100, 19 * 3),
                 QByteArray::fromHex("103020").repeated(19));

        // Once the bus is fast again, later colors keep updating normally.
        session.bus->transferDelayMs = 0;
        session.bus->log.clear();
        const QList<QRgb> second(19, qRgb(0xaa, 0xbb, 0xcc));
        for (int call = 0; call < 20; ++call) {
            QVERIFY2(session.host.renderFrame(second), qPrintable(session.host.error()));
        }
        QCOMPARE(session.bus->registers.mid(0x8100, 19 * 3),
                 QByteArray::fromHex("aaccbb").repeated(19));
        QVERIFY2(session.host.shutdown(false), qPrintable(session.host.error()));
    }

    void fullFrameCadence_data()
    {
        QTest::addColumn<int>("rate");
        QTest::newRow("ten") << 10;
        QTest::newRow("thirty") << 30;
    }

    void fullFrameCadence()
    {
        QFETCH(int, rate);
        Session session("AUMA0-E6K5-0107", 19);
        QVERIFY(session.start());
        QVERIFY(session.host.setProperty("updatesPerSecond", rate));
        int passes = 0;
        for (int frame = 0; frame < 30; ++frame) {
            session.bus->log.clear();
            const QList<QRgb> colors(19, qRgb(frame * 7, 40, 90));
            bool pending = true;
            QVERIFY(session.host.renderFrame(colors, &pending));
            QVERIFY(!pending);
            if (!session.bus->log.isEmpty()) {
                ++passes;
                QCOMPARE(session.bus->log, frameLog(colors));
            }
        }
        QCOMPARE(passes, rate);
        QVERIFY(session.host.shutdown(false));
    }

    void clockStepsBetweenLeds()
    {
        Session session("AUMA0-E6K5-0107", 5);
        QVERIFY(session.start());
        auto *engine = session.host.findChild<QJSEngine *>();
        // The third reading goes backwards but is still ahead of the start.
        QVERIFY(!engine->evaluate("var times = [100, 200, 150, 150, 10000, 10000, 10100, 10250];"
                                  "Date.now = () => times.shift();").isError());
        session.bus->log.clear();
        const QList<QRgb> colors(5, qRgb(10, 20, 30));
        for (int written : {2, 3, 5}) {
            bool pending = false;
            QVERIFY(session.host.renderFrame(colors, &pending));
            QCOMPARE(pending, written < 5);
            QCOMPARE(session.bus->log, frameLog(colors).first(2 * written));
        }
        QVERIFY(session.host.shutdown(false));
    }

    void splitFrameNoStarvationAndCadence()
    {
        Session session("AUMA0-E6K5-0107", 19);
        QVERIFY(session.start());
        QVERIFY(session.host.setProperty("updatesPerSecond", 30));
        session.bus->log.clear();

        // Four 70 ms LED writes cross the 250 ms chunk limit.
        auto *engine = session.host.findChild<QJSEngine *>();
        QVERIFY(!engine->evaluate("var now = 0; Date.now = () => (now += 70);").isError());
        // Changing every LED on every Render call must sweep LEDs 0..18 in order without starving later LEDs.
        QSet<int> touched;
        for (int call = 0; call < 5; ++call) {
            session.bus->log.clear();
            QList<QRgb> frame(19);
            for (int led = 0; led < 19; ++led) {
                frame[led] = qRgb((call * 25 + led * 7 + 10) % 256, 40, 80);
            }
            bool pending = false;
            QVERIFY2(session.host.renderFrame(frame, &pending), qPrintable(session.host.error()));
            QCOMPARE(pending, call < 4);
            QVERIFY(session.bus->log.size() > 0 && session.bus->log.size() <= 8);
            QCOMPARE(session.bus->log.size() % 2, 0);
            for (int i = 0; i < session.bus->log.size(); i += 2) {
                QCOMPARE(session.bus->log[i].kind, Word);
                QCOMPARE(session.bus->log[i + 1].kind, Block);
                const int address = ((session.bus->log[i].value & 255) << 8)
                    | (session.bus->log[i].value >> 8);
                touched.insert((address - 0x8100) / 3);
            }
        }
        QCOMPARE(touched.size(), 19);

        // At 2 updates/s, a 19-LED frame keeps a ~2-second keepalive rewriting every LED.
        QVERIFY(session.host.setProperty("updatesPerSecond", 2));
        const QList<QRgb> steady(19, qRgb(0x40, 0x50, 0x60));
        for (int call = 0; call < 25; ++call) {
            QVERIFY(session.host.renderFrame(steady));
        }
        // Wipe direct bank to verify the 60-call keepalive rewrites every LED.
        session.bus->registers.replace(0x8100, 19 * 3, QByteArray(19 * 3, '\0'));
        session.bus->log.clear();
        for (int call = 0; call < 65; ++call) {
            const auto before = session.bus->log.size();
            QVERIFY(session.host.renderFrame(steady));
            QVERIFY(session.bus->log.size() - before <= 8);
        }
        QCOMPARE(session.bus->registers.mid(0x8100, 19 * 3),
                 QByteArray::fromHex("406050").repeated(19));

        // Sub-perceptible delta is suppressed until stable, then written completely across split calls.
        const QList<QRgb> subtle(19, qRgb(0x41, 0x50, 0x60));
        session.bus->log.clear();
        for (int call = 1; call <= 14; ++call) {
            QVERIFY(session.host.renderFrame(subtle));
        }
        // Still waiting for stability (15 identical calls).
        QCOMPARE(session.bus->registers.mid(0x8100, 19 * 3),
                 QByteArray::fromHex("406050").repeated(19));
        for (int call = 15; call <= 35; ++call) {
            QVERIFY(session.host.renderFrame(subtle));
        }
        QCOMPARE(session.bus->registers.mid(0x8100, 19 * 3),
                 QByteArray::fromHex("416050").repeated(19));
        QVERIFY(session.host.shutdown(false));
    }

    void idleSettlingAtEveryRate_data()
    {
        QTest::addColumn<int>("rate");
        for (int rate = 1; rate <= 30; ++rate) {
            QTest::newRow(qPrintable(QString("32-leds-rate-%1").arg(rate))) << rate;
        }
    }

    void idleSettlingAtEveryRate()
    {
        QFETCH(int, rate);
        // Simulate a slow but responsive bus at the largest supported layout.
        Session session("AUMA0-E6K5-0107", 32);
        QVERIFY(session.start());
        QVERIFY(session.host.setProperty("updatesPerSecond", rate));
        const QList<QRgb> initial(32, qRgb(0x20, 0x30, 0x40));
        // Complete the initial full pass, then advance near the worst-case cadence/keepalive phase.
        for (int call = 0; call < 60; ++call) {
            QVERIFY(session.host.renderFrame(initial));
        }
        auto *engine = session.host.findChild<QJSEngine *>();
        QVERIFY(!engine->evaluate("var now = 0; Date.now = () => (now += 251);").isError());
        // Begin a keepalive, then change the color before the pass completes.
        QList<QRgb> mid(32, qRgb(0x20, 0x30, 0x40));
        for (int led = 0; led < 32; ++led) {
            mid[led] = qRgb(0x60, 0x70, 0x80);
        }
        bool pending = false;
        QVERIFY(session.host.renderFrame(mid, &pending));
        QVERIFY(pending);
        const QList<QRgb> finalColor(32, qRgb(0x61, 0x70, 0x80));
        const QByteArray expectedBytes = QByteArray::fromHex("618070").repeated(32);

        int completed = 0;
        for (int call = 0; completed < 100 && call < 300; ++call) {
            const auto before = session.bus->log.size();
            QVERIFY2(session.host.renderFrame(finalColor, &pending), qPrintable(session.host.error()));
            QVERIFY(session.bus->log.size() - before <= 2);
            completed += !pending;
            if (call == 99) {
                QCOMPARE(session.bus->registers.mid(0x8100, 32 * 3), expectedBytes);
                QVERIFY(completed < 100);
            }
        }
        QCOMPARE(completed, 100);
        QVERIFY(!pending);
        QCOMPARE(session.bus->registers.mid(0x8100, 32 * 3), expectedBytes);
        QVERIFY(session.host.shutdown(false));
    }

    void budgetExpiryLoggingAndHostRefusedCleanup()
    {
        static std::mutex logMutex;
        static QStringList capturedWarnings;
        {
            std::lock_guard<std::mutex> lock(logMutex);
            capturedWarnings.clear();
        }
        static QtMessageHandler previous = nullptr;
        previous = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &ctx,
                                             const QString &msg) {
            if (type == QtWarningMsg) {
                std::lock_guard<std::mutex> lock(logMutex);
                capturedWarnings.append(msg);
            }
            if (previous) {
                previous(type, ctx, msg);
            }
        });
        const auto restoreHandler = qScopeGuard([] { qInstallMessageHandler(previous); });

        Session session("AUMA0-E6K5-0107", 19);
        const QString deviceId = "smbus:0000:01:00.0:0123456789abcdef:0x67";
        session.host.setDeviceId(deviceId);
        QVERIFY2(session.start(), qPrintable(session.host.error()));
        QSignalSpy messages(&session.host, &PluginHost::messageLogged);
        session.bus->log.clear();

        // Simulate an under-reporting wall clock. The independent steady watchdog
        // must still stop this pass, even though each transfer takes only 160 ms.
        auto *engine = session.host.findChild<QJSEngine *>();
        QVERIFY(!engine->evaluate("var now = 0; Date.now = () => ++now;").isError());
        session.bus->transferDelayMs = 160;
        const QList<QRgb> colors(19, qRgb(0xde, 0xad, 0xbe));
        QVERIFY(!session.host.renderFrame(colors));
        QVERIFY(session.host.failed());
        QVERIFY(session.host.error().contains("1000 ms execution budget"));

        QStringList warnings;
        {
            std::lock_guard<std::mutex> lock(logMutex);
            warnings = capturedWarnings;
        }
        QCOMPARE(warnings.size(), 1);
        const QString line = warnings.first();
        QVERIFY2(line.contains(deviceId), qPrintable(line));
        QVERIFY2(line.contains("Render"), qPrintable(line));
        QVERIFY2(line.contains("1000 ms budget"), qPrintable(line));
        QVERIFY2(line.contains("elapsed"), qPrintable(line));
        QVERIFY2(line.contains("bus operations"), qPrintable(line));
        // Operation in progress at expiry must be counted: >= 6 operations at 160 ms each.
        const QRegularExpression opRe(R"(bus operations (\d+), slowest (writeWordData|writeBlockData) \((\d+) ms\))");
        const auto match = opRe.match(line);
        QVERIFY2(match.hasMatch(), qPrintable(line));
        QVERIFY2(match.captured(1).toInt() >= 6, qPrintable(line));
        QVERIFY2(match.captured(1).toInt() == session.bus->log.size(), qPrintable(line));
        QVERIFY2(match.captured(3).toInt() >= 140, qPrintable(line));
        // Register addresses, commands and color payloads must never appear in the log.
        for (const char *secret : {"8100", "8103", "8020", "80a0", "dead", "debe", "adbe"}) {
            QVERIFY2(!line.toLower().contains(secret), qPrintable(line));
        }

        const auto opsBeforeShutdown = session.bus->log.size();
        session.bus->transferDelayMs = 0;
        QVERIFY(!session.host.shutdown(false));
        QCOMPARE(session.bus->log.size(), opsBeforeShutdown);
        QVERIFY(session.host.error().contains("1000 ms execution budget"));
        QVERIFY(!messages.isEmpty());
        const QString cleanup = messages.last()[0].toString();
        QVERIFY2(cleanup.contains("restoration not written"), qPrintable(cleanup));
        QVERIFY2(cleanup.contains("refused by host"), qPrintable(cleanup));
        QVERIFY2(!cleanup.contains("bus error"), qPrintable(cleanup));
        // Cleanup refusal after an already-logged failure must not emit a second runtime warning.
        {
            std::lock_guard<std::mutex> lock(logMutex);
            QCOMPARE(capturedWarnings.size(), 1);
        }
    }
};

int runAsusTests(int argc, char **argv)
{
    AsusTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "asus_tests.moc"
