#include "hidrawenumerator.h"
#include "hidrawtransport.h"
#include "compositeenumerator.h"
#include "devicemanager.h"
#include "virtualenumerator.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>
#include <atomic>
#include <thread>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {
int threadCount()
{
    QFile status("/proc/self/status");
    if (!status.open(QIODevice::ReadOnly)) {
        return -1;
    }
    for (const auto &line : status.readAll().split('\n')) {
        if (line.startsWith("Threads:")) {
            return line.mid(8).trimmed().toInt();
        }
    }
    return -1;
}

struct OwnedFd {
    int fd;
    ~OwnedFd() { ::close(fd); }
};

struct DrainingPeer {
    explicit DrainingPeer(int descriptor) : fd(descriptor), worker([this] {
        char bytes[4096];
        for (;;) {
            const auto count = ::read(fd, bytes, sizeof(bytes));
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count <= 0) {
                return;
            }
            received += count;
        }
    }) {}
    ~DrainingPeer()
    {
        ::shutdown(fd, SHUT_RDWR);
        worker.join();
        ::close(fd);
    }
    int fd;
    std::atomic<qint64> received{0};
    std::thread worker;
};

bool put(const QString &path, const QByteArray &bytes)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

struct Tree {
    QTemporaryDir temp;
    QString sys = temp.filePath("sys");
    QString dev = temp.filePath("dev");
    Tree()
    {
        QDir().mkpath(sys + "/class/hidraw");
        QDir().mkpath(dev);
    }
    bool add(int node, int interface, const QByteArray &bus = "0003")
    {
        const QString parent = sys + QString("/devices/usb1/1-13.2/1-13.2:1.%1").arg(interface);
        const QString device = parent + QString("/0003:16D2:1F01.%1").arg(node);
        const QString entry = sys + QString("/class/hidraw/hidraw%1").arg(node);
        return put(parent + "/bInterfaceNumber", QByteArray::number(interface, 16))
            && put(device + "/uevent", "HID_ID=" + bus + ":000016D2:00001F01\n"
                   "HID_NAME=Test controller\nHID_PHYS=usb-0000:00:14.0-13.2/input0\nHID_UNIQ=PRIVATE\n")
            && put(device + "/report_descriptor", QByteArray::fromHex("06abff0902a101c0"))
            && QDir().mkpath(entry) && QFile::link(device, entry + "/device");
    }
    QString descriptorPath(int node) const
    {
        return sys + QString("/class/hidraw/hidraw%1/device/report_descriptor").arg(node);
    }
    void remove(int node)
    {
        QDir(sys + QString("/class/hidraw/hidraw%1").arg(node)).removeRecursively();
    }
};

class InjectedEnumerator : public HidrawEnumerator {
public:
    explicit InjectedEnumerator(Tree &tree) : HidrawEnumerator(tree.sys, tree.dev) {}
    std::atomic<int> opens{0};
    int peer = -1;
    bool deny = false;
    ~InjectedEnumerator() override
    {
        if (peer >= 0) {
            ::close(peer);
        }
    }
    std::unique_ptr<Transport> open(const DeviceEndpoint &, QString *error) override
    {
        ++opens;
        if (deny) {
            *error = "Injected permission denied";
            return {};
        }
        int sockets[2];
        if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sockets)) {
            *error = "Cannot create test socket";
            return {};
        }
        peer = sockets[1];
        return std::make_unique<HidrawTransport>(sockets[0]);
    }
};

QByteArray multiCollectionDescriptor()
{
    QByteArray bytes;
    for (int i = 0; i < 5; ++i) {
        bytes += QByteArray::fromHex("05010906a101c0");
    }
    // The sixth collection models the F75's separate input and feature sizes.
    bytes += QByteArray::fromHex("0600ff0901a1018506750895078102960702b102c0");
    bytes += QByteArray::fromHex("0600ff0902a101850275039502b102c0");
    return bytes;
}

QByteArray plugin()
{
    return R"JS(
// Source: invented test protocol, no external device protocol.
export function Name() { return 'HID test'; }
export function Type() { return 'hid'; }
export function VendorId() { return 0x16d2; }
export function ProductId() { return 0x1f01; }
export function Size() { return [1, 1]; }
export function LedNames() { return ['LED']; }
export function LedPositions() { return [[0, 0]]; }
export function Validate(e) {
    return e.interface === 0 && e.usagePage === 0xffab && e.usage === 2 && e.collection === 0;
}
export function Initialize() {}
export function Render() { device.write([0].concat(device.colors()), 4); }
export function Shutdown() {}
)JS";
}
}

class HidrawTests : public QObject
{
    Q_OBJECT
private slots:
    void enumeration()
    {
        Tree tree;
        QVERIFY(tree.add(0, 0));
        QVERIFY(tree.add(1, 1));
        QVERIFY(tree.add(2, 2, "0005"));
        HidrawEnumerator enumerator(tree.sys, tree.dev);
        const auto endpoints = enumerator.endpoints();
        QCOMPARE(endpoints.size(), 2);
        for (int i = 0; i < 2; ++i) {
            const auto endpoint = endpoints[i];
            QCOMPARE(endpoint.interface, i);
            QCOMPARE(endpoint.vendorId, 0x16d2);
            QCOMPARE(endpoint.productId, 0x1f01);
            QCOMPARE(endpoint.name, QString("Test controller"));
            QCOMPARE(endpoint.usagePage, 0xffab);
            QCOMPARE(endpoint.usage, 2);
            QCOMPARE(endpoint.collection, 0);
            QCOMPARE(endpoint.id(), QString("hid:16d2:1f01:1-13.2:1.%1").arg(i));
            QVERIFY(endpoint.serial.isEmpty());
            QVERIFY(!endpoint.properties().values().contains("PRIVATE"));
        }
        tree.remove(0);
        QVERIFY(tree.add(7, 0));
        QTRY_COMPARE(enumerator.endpoints().size(), 2);
        QTest::qWait(350);
        QStringList ids;
        for (const auto &endpoint : enumerator.endpoints()) {
            ids.append(endpoint.id());
        }
        QVERIFY(ids.contains(endpoints[0].id()));
    }

    void descriptor_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<int>("page");
        QTest::addColumn<int>("usage");
        QTest::newRow("one-byte") << QByteArray::fromHex("05010906a101c0") << 1 << 6;
        QTest::newRow("vendor-page") << QByteArray::fromHex("06abff0902a101c0") << 0xffab << 2;
        QTest::newRow("four-byte-page") << QByteArray::fromHex("07abff00000902a101") << 0xffab << 2;
        QTest::newRow("extended-usage") << QByteArray::fromHex("05010b0300abffa101") << 0xffab << 3;
        QTest::newRow("long-item") << QByteArray::fromHex("fe0277aabb05010906a101") << 1 << 6;
        QTest::newRow("push-pop") << QByteArray::fromHex("0501a406abffb40906a101") << 1 << 6;
        QTest::newRow("first-collection") << QByteArray::fromHex("05010906a101c006abff0902a101") << 1 << 6;
        QTest::newRow("truncated") << QByteArray::fromHex("07abff") << 0 << 0;
        QTest::newRow("truncated-long") << QByteArray::fromHex("fe0577aa") << 0 << 0;
        QTest::newRow("missing-long-header") << QByteArray::fromHex("fe05") << 0 << 0;
        QTest::newRow("pop-underflow") << QByteArray::fromHex("b40901a101") << 0 << 0;
        QTest::newRow("end-underflow") << QByteArray::fromHex("c005010906a101") << 0 << 0;
        QTest::newRow("no-collection") << QByteArray::fromHex("05010906") << 0 << 0;
    }

    void descriptor()
    {
        QFETCH(QByteArray, bytes);
        QFETCH(int, page);
        QFETCH(int, usage);
        QCOMPARE(HidrawEnumerator::collectionUsage(bytes), qMakePair(page, usage));
    }

    void featureDescriptors_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<QVariantList>("reports");
        const auto report = [](int id, int length) {
            return QVariantList{QVariantMap{{"id", id}, {"length", length}}};
        };
        QTest::newRow("seven-collections") << multiCollectionDescriptor()
            << QVariantList{QVariantMap{{"id", 2}, {"length", 2}},
                            QVariantMap{{"id", 6}, {"length", 520}}};
        QTest::newRow("unnumbered") << QByteArray::fromHex("05010906a10175039503b102c0")
            << report(0, 3);
        QTest::newRow("sum-before-rounding")
            << QByteArray::fromHex("05010906a101850675039501b102b102c0") << report(6, 2);
        QTest::newRow("same-id-across-collections")
            << QByteArray::fromHex("05010906a101850675089502b102c00902a1019503b102c0")
            << report(6, 6);
        QTest::newRow("push-pop-all-globals")
            << QByteArray::fromHex("05010906a101850675089502a4850275039503b102b4b102c0")
            << QVariantList{QVariantMap{{"id", 2}, {"length", 3}},
                            QVariantMap{{"id", 6}, {"length", 3}}};
        QTest::newRow("long-item")
            << QByteArray::fromHex("05010906a10175089501fe0277aabbb102c0") << report(0, 2);
        QTest::newRow("empty") << QByteArray() << QVariantList{};
        QTest::newRow("input-output-only")
            << QByteArray::fromHex("05010906a10185067508950781029102c0") << QVariantList{};
        const auto valid = multiCollectionDescriptor();
        QTest::newRow("truncated-after-feature") << (valid + QByteArray::fromHex("77ab")) << QVariantList{};
        QTest::newRow("truncated-long-after-feature") << (valid + QByteArray::fromHex("fe0577aa")) << QVariantList{};
        QTest::newRow("missing-long-header") << (valid + QByteArray::fromHex("fe05")) << QVariantList{};
        QTest::newRow("pop-underflow") << (valid + QByteArray::fromHex("b4")) << QVariantList{};
        QTest::newRow("unclosed-push") << (valid + QByteArray::fromHex("a4")) << QVariantList{};
        QTest::newRow("unclosed-collection") << valid.chopped(1) << QVariantList{};
        QTest::newRow("end-underflow") << (valid + QByteArray::fromHex("c0")) << QVariantList{};
        QTest::newRow("invalid-id-zero")
            << QByteArray::fromHex("05010906a101850075089501b102c0") << QVariantList{};
        QTest::newRow("missing-size-count")
            << QByteArray::fromHex("05010906a1018506b102c0") << QVariantList{};
        QTest::newRow("empty-size-item")
            << QByteArray::fromHex("05010906a101749501b102c0") << QVariantList{};
        QTest::newRow("overflow")
            << QByteArray::fromHex("05010906a10177ffffffff97ffffffffb102c0") << QVariantList{};
    }

    void featureDescriptors()
    {
        QFETCH(QByteArray, bytes);
        QFETCH(QVariantList, reports);
        Tree tree;
        QVERIFY(tree.add(0, 1));
        QVERIFY(put(tree.descriptorPath(0), bytes));
        HidrawEnumerator enumerator(tree.sys, tree.dev);
        const auto endpoint = enumerator.endpoints().first();
        QCOMPARE(endpoint.featureReports, reports);
        QCOMPARE(endpoint.properties().value("featureReports").toList(), reports);
        const auto usage = HidrawEnumerator::collectionUsage(bytes);
        QCOMPARE(endpoint.usagePage, usage.first);
        QCOMPARE(endpoint.usage, usage.second);
        // Even a malformed tail preserves the legacy first-collection result.
        if (!bytes.isEmpty()) {
            QCOMPARE(endpoint.usagePage, 1);
            QCOMPARE(endpoint.usage, 6);
        }
    }

    void featureDiscoveryAndValidate()
    {
        Tree tree;
        QVERIFY(tree.add(0, 1));
        QVERIFY(put(tree.descriptorPath(0), multiCollectionDescriptor()));
        auto source = plugin();
        source.replace("return e.interface === 0 && e.usagePage === 0xffab && e.usage === 2 && e.collection === 0;",
                       "return e.interface === 1 && Array.isArray(e.featureReports) && "
                       "e.featureReports.some(r => r.id === 6 && r.length === 520);");
        QTemporaryDir plugins;
        const auto path = plugins.filePath("test.js");
        QVERIFY(put(path, source));
        HidrawEnumerator enumerator(tree.sys, tree.dev);
        const auto endpoint = enumerator.endpoints().first();
        PluginMetadata metadata;
        QString error;
        bool accepted = false;
        QVERIFY2(PluginHost::probe(path, &metadata, &error, endpoint.properties(), &accepted), qPrintable(error));
        QVERIFY(accepted);
        QSignalSpy changes(&enumerator, &DeviceEnumerator::changed);
        QVERIFY(put(tree.descriptorPath(0), multiCollectionDescriptor() + QByteArray::fromHex("77ab")));
        enumerator.rescan();
        QCOMPARE(changes.size(), 1);
        const auto malformed = enumerator.endpoints().first();
        QCOMPARE(malformed.id(), endpoint.id());
        QCOMPARE(malformed.usage, endpoint.usage);
        QCOMPARE(malformed.usagePage, endpoint.usagePage);
        QVERIFY2(PluginHost::probe(path, &metadata, &error, malformed.properties(), &accepted), qPrintable(error));
        QVERIFY(!accepted);
        QVERIFY(QFile::remove(tree.descriptorPath(0)));
        enumerator.rescan();
        QVERIFY(enumerator.endpoints().first().featureReports.isEmpty());
        for (const auto &bus : {"virtual", "smbus"}) {
            DeviceEndpoint other;
            other.bus = bus;
            QCOMPARE(other.properties().value("featureReports").toList(), QVariantList{});
        }
    }

    void hotplug()
    {
        Tree tree;
        HidrawEnumerator enumerator(tree.sys, tree.dev);
        QSignalSpy changes(&enumerator, &DeviceEnumerator::changed);
        QVERIFY(tree.add(0, 0));
        QTRY_COMPARE(changes.size(), 1);
        QVERIFY(put(tree.dev + "/unrelated", ""));
        QTest::qWait(350);
        QCOMPARE(changes.size(), 1);
        tree.remove(0);
        QTRY_COMPARE(changes.size(), 2);
        QTest::qWait(350);
        QCOMPARE(changes.size(), 2);
    }

    void missingNode()
    {
        Tree tree;
        QVERIFY(tree.add(0, 0));
        HidrawEnumerator enumerator(tree.sys, tree.dev);
        QString error;
        QVERIFY(!enumerator.open(enumerator.endpoints().first(), &error));
        QVERIFY(error.contains("went away"));
    }

    void deniedNode()
    {
        if (::geteuid() == 0) {
            QSKIP("Root bypasses file permissions");
        }
        Tree tree;
        QVERIFY(tree.add(0, 0));
        const auto node = tree.dev + "/hidraw0";
        QVERIFY(put(node, ""));
        QVERIFY(QFile::setPermissions(node, {}));
        HidrawEnumerator enumerator(tree.sys, tree.dev);
        QString error;
        QVERIFY(!enumerator.open(enumerator.endpoints().first(), &error));
        QVERIFY(error.contains("udev"));
    }

    void socketTransport()
    {
        int sockets[2];
        QCOMPARE(::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK, 0, sockets), 0);
        QString error;
        const int owned = sockets[0];
        {
            HidrawTransport transport(owned);
            const QByteArray packet = QByteArray::fromHex("00a5123456");
            QCOMPARE(transport.write(packet, &error), packet.size());
            QVERIFY(error.isEmpty());
            char data[32];
            const int count = int(::read(sockets[1], data, sizeof(data)));
            QCOMPARE(QByteArray(data, count), packet);
            QCOMPARE(::write(sockets[1], packet.constData(), size_t(packet.size())), packet.size());
            QCOMPARE(transport.read(32, 100, &error), packet);
            QVERIFY(error.isEmpty());
            QElapsedTimer timer;
            timer.start();
            QVERIFY(transport.read(32, 20, &error).isEmpty());
            QVERIFY(error.isEmpty());
            QVERIFY(timer.elapsed() >= 15);
            QVERIFY(timer.elapsed() < 500);
            QCOMPARE(transport.sendFeatureReport(packet, &error), -1);
            QVERIFY(!error.isEmpty());
            QVERIFY(transport.getFeatureReport(0, 8, &error).isEmpty());
            QVERIFY(!error.isEmpty());
            ::close(sockets[1]);
            QVERIFY(transport.read(32, 100, &error).isEmpty());
            QVERIFY(error.contains("went away"));
            QCOMPARE(transport.write(packet, &error), -1);
            QVERIFY(!error.isEmpty());
        }
        QCOMPARE(::fcntl(owned, F_GETFD), -1);
        QCOMPARE(errno, EBADF);
    }

    void writeTimeout()
    {
        int sockets[2];
        QCOMPARE(::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK, 0, sockets), 0);
        HidrawTransport transport(sockets[0]);
        const QByteArray bytes(1024, 'x');
        while (::send(sockets[0], bytes.constData(), size_t(bytes.size()), MSG_NOSIGNAL) > 0) {
        }
        QCOMPARE(errno, EAGAIN);
        QString error;
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(transport.write(bytes, &error), -1);
        QVERIFY(error.contains("timed out"));
        QVERIFY(timer.elapsed() >= 200);
        QVERIFY(timer.elapsed() < 750);
        ::close(sockets[1]);
    }

    void sustainedWrites()
    {
        int sockets[2];
        QCOMPARE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
        const int initial = threadCount();
        DrainingPeer peer(sockets[1]);
        const int baseline = threadCount();
        QVERIFY(baseline > 0);
        {
            HidrawTransport transport(sockets[0]);
            // Construction is lazy; only the first nonempty output starts a helper.
            QCOMPARE(threadCount(), baseline);
            const QByteArray packet(64, 'x');
            QString error;
            QElapsedTimer timer;
            timer.start();
            for (int i = 0; i < 5000; ++i) {
                QCOMPARE(transport.write(packet, &error), packet.size());
                QVERIFY2(error.isEmpty(), qPrintable(error));
            }
            const auto elapsed = timer.elapsed();
            qInfo() << "5000 transport writes:" << elapsed << "ms";
            QVERIFY2(elapsed < 750, "5000 writes must finish well under one second");
            const int after = threadCount();
            QVERIFY(after >= baseline);
            QVERIFY(after <= baseline + 1);
            QTRY_COMPARE(peer.received.load(), qint64(5000 * packet.size()));
        }
        QTRY_COMPARE(threadCount(), initial);
    }

    void blockedKernelWrite()
    {
        int sockets[2];
        QCOMPARE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
        OwnedFd peer{sockets[1]};
        const int baseline = threadCount();
        QVERIFY(baseline > 0);
        auto transport = std::make_unique<HidrawTransport>(sockets[0]);
        int capacity = 4096;
        QCOMPARE(::setsockopt(sockets[0], SOL_SOCKET, SO_SNDBUF, &capacity, sizeof(capacity)), 0);
        socklen_t size = sizeof(capacity);
        QCOMPARE(::getsockopt(sockets[0], SOL_SOCKET, SO_SNDBUF, &capacity, &size), 0);
        const int flags = ::fcntl(sockets[0], F_GETFL);
        QVERIFY(flags >= 0);
        // Model a hidraw driver that ignores O_NONBLOCK inside output write.
        // Poll sees free space, but send cannot finish this oversized request.
        QCOMPARE(::fcntl(sockets[0], F_SETFL, flags & ~O_NONBLOCK), 0);
        const QByteArray packet(capacity * 4, 'x');
        QString error;
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(transport->write(packet, &error), -1);
        QCOMPARE(error, QString("HID write timed out."));
        QVERIFY(timer.elapsed() >= 200);
        QVERIFY(timer.elapsed() < 750);
        QCOMPARE(threadCount(), baseline + 1);
        timer.restart();
        QCOMPARE(transport->write(packet, &error), -1);
        QCOMPARE(error, QString("HID device went away."));
        QVERIFY(transport->read(8, 1000, &error).isEmpty());
        QCOMPARE(error, QString("HID device went away."));
        QCOMPARE(transport->sendFeatureReport(packet, &error), -1);
        QCOMPARE(error, QString("Invalid or unavailable HID feature report."));
        QVERIFY(transport->getFeatureReport(0, 8, &error).isEmpty());
        QVERIFY(timer.elapsed() < 100);
        timer.restart();
        transport.reset();
        QVERIFY(timer.elapsed() < 100);
        QCOMPARE(::fcntl(sockets[0], F_GETFD), -1);
        QCOMPARE(errno, EBADF);
        // Let the abandoned syscall return after its transport has been freed.
        // MSG_NOSIGNAL makes cleanup safe even on an early assertion failure.
        QCOMPARE(::shutdown(peer.fd, SHUT_RDWR), 0);
        QTRY_COMPARE(threadCount(), baseline);
    }

    void pipeTransport()
    {
        int descriptors[2];
        QCOMPARE(::pipe2(descriptors, O_NONBLOCK | O_CLOEXEC), 0);
        OwnedFd reader{descriptors[0]};
        const int baseline = threadCount();
        QVERIFY(baseline > 0);
        {
            HidrawTransport transport(descriptors[1]);
            QString error;
            QCOMPARE(transport.write("report", &error), 6);
            QVERIFY(error.isEmpty());
            char bytes[16];
            QCOMPARE(::read(reader.fd, bytes, sizeof(bytes)), 6);
            QCOMPARE(QByteArray(bytes, 6), QByteArray("report"));
            QCOMPARE(threadCount(), baseline + 1);
        }
        QTRY_COMPARE(threadCount(), baseline);
    }

    void endToEndAndFailure()
    {
        Tree tree;
        QVERIFY(tree.add(0, 0));
        QVERIFY(tree.add(1, 1));
        QTemporaryDir plugins;
        QVERIFY(put(plugins.filePath("test.js"), plugin()));
        InjectedEnumerator enumerator(tree);
        DeviceManager manager(&enumerator, {plugins.path()});
        manager.start();
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("running"));
        QCOMPARE(enumerator.opens.load(), 1);
        const QString id = enumerator.endpoints().first().id();
        manager.setFrame(id, {qRgb(1, 2, 3)});
        char bytes[16];
        QByteArray packet;
        QTRY_VERIFY(([&] {
            const auto count = ::read(enumerator.peer, bytes, sizeof(bytes));
            if (count > 0) {
                packet = QByteArray(bytes, count);
            }
            return !packet.isEmpty();
        })());
        QCOMPARE(packet, QByteArray::fromHex("00010203"));
        ::close(enumerator.peer);
        enumerator.peer = -1;
        manager.setFrame(id, {qRgb(4, 5, 6)});
        QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("failed"));
        QVERIFY(!manager.devices().first().toObject().value("error").toString().isEmpty());
        QVERIFY(put(tree.dev + "/unrelated", ""));
        QTest::qWait(350);
        // A real endpoint change also must not restart a still-present failed device.
        QVERIFY(tree.add(2, 2));
        QTest::qWait(350);
        QCOMPARE(enumerator.opens.load(), 1);
        tree.remove(0);
        QTRY_VERIFY(manager.devices().isEmpty());
        QVERIFY(tree.add(0, 0));
        QTRY_COMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("running"));
        QCOMPARE(enumerator.opens.load(), 2);
    }

    void permissionFailureDoesNotRetry()
    {
        Tree tree;
        QVERIFY(tree.add(0, 0));
        QTemporaryDir plugins;
        QVERIFY(put(plugins.filePath("test.js"), plugin()));
        InjectedEnumerator enumerator(tree);
        enumerator.deny = true;
        DeviceManager manager(&enumerator, {plugins.path()});
        manager.start();
        QTRY_COMPARE(manager.devices().first().toObject().value("state").toString(), QString("failed"));
        QVERIFY(tree.add(1, 1));
        QTest::qWait(400);
        QCOMPARE(enumerator.opens.load(), 1);
    }

    void unmatchedNeverOpens()
    {
        Tree tree;
        QVERIFY(tree.add(0, 0));
        auto *hid = new InjectedEnumerator(tree);
        CompositeEnumerator enumerator({new VirtualEnumerator, hid});
        QTemporaryDir plugins;
        auto source = plugin();
        source.replace("0x1f01", "0x1f02");
        QVERIFY(put(plugins.filePath("test.js"), source));
        DeviceManager manager(&enumerator, {plugins.path()});
        manager.start();
        QTest::qWait(100);
        QVERIFY(manager.devices().isEmpty());
        QCOMPARE(hid->opens.load(), 0);
    }

    void udevConsistency()
    {
        const QString rulesPath = QFINDTESTDATA("../pkgbuild/60-omaneon.rules");
        QFile file(rulesPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QSet<QString> rules;
        bool smbusRule = false;
        const QRegularExpression rule("ATTRS\\{idVendor\\}==\"([0-9a-f]{4})\".*"
                                      "ATTRS\\{idProduct\\}==\"([0-9a-f]{4})\"");
        for (const auto &line : QString::fromUtf8(file.readAll()).split('\n')) {
            if (line.trimmed().isEmpty() || line.trimmed().startsWith('#')) {
                continue;
            }
            if (line.contains("SUBSYSTEM==\"i2c-dev\"")) {
                QVERIFY(!smbusRule);
                QVERIFY(line.contains("ATTR{name}==\"NVIDIA i2c adapter*\""));
                QVERIFY(line.contains("ATTRS{class}==\"0x03????\""));
                QVERIFY(line.contains("TAG+=\"uaccess\""));
                smbusRule = true;
                continue;
            }
            const auto match = rule.match(line);
            QVERIFY2(match.hasMatch(), qPrintable(line));
            QVERIFY(line.contains("SUBSYSTEM==\"hidraw\""));
            QVERIFY(line.contains("TAG+=\"uaccess\""));
            const auto id = match.captured(1) + ':' + match.captured(2);
            if (id == "046d:c08b" || id == "258a:010c") {
                // Shared USB IDs must never grant access to the pointer or boot keyboard interface.
                QVERIFY(line.contains("IMPORT{builtin}=\"usb_id\""));
                QVERIFY(line.contains("ENV{ID_USB_INTERFACE_NUM}==\"01\""));
                QVERIFY(!line.contains("ENV{ID_USB_INTERFACE_NUM}==\"00\""));
            }
            if (id == "046d:0ab5") {
                // Restrict receiver access to HID++ interface 3; interfaces 0-2 are USB audio.
                QVERIFY(line.contains("IMPORT{builtin}=\"usb_id\""));
                QVERIFY(line.contains("ENV{ID_USB_INTERFACE_NUM}==\"03\""));
            }
            QVERIFY(!rules.contains(id));
            rules.insert(id);
        }
        QVERIFY(smbusRule);
        QSet<QString> plugins;
        QDir dir(QFileInfo(QFINDTESTDATA("../plugins/virtual.js")).absolutePath());
        for (const auto &name : dir.entryList({"*.js"}, QDir::Files)) {
            PluginMetadata metadata;
            QString error;
            QVERIFY2(PluginHost::probe(dir.filePath(name), &metadata, &error), qPrintable(error));
            if (metadata.type == "smbus") {
                // Every bundled SMBus plugin must match a packaged adapter rule.
                QVERIFY(smbusRule);
                PluginHost host;
                QVERIFY(host.load(dir.filePath(name)));
                bool matched = false;
                const QVariantMap nvidia{{"name", "NVIDIA i2c adapter 0 at 1:00.0"},
                    {"pciVendor", 0x10de}, {"pciDevice", 0x2504}, {"pciSubsystemVendor", 0x1043},
                    {"pciSubsystemDevice", 0x87f3}, {"pciClass", 0x030000}};
                QVERIFY(host.matchAdapter(nvidia, &matched));
                QVERIFY2(matched, "Bundled SMBus plugin needs a corresponding packaged adapter rule/test");
            }
            if (metadata.type == "hid") {
                plugins.insert(QString("%1:%2").arg(metadata.vendorId, 4, 16, QChar('0'))
                               .arg(metadata.productId, 4, 16, QChar('0')));
            }
        }
        for (const auto &id : plugins) {
            QVERIFY2(rules.contains(id), qPrintable(id));
        }
        for (const auto &id : rules) {
            QVERIFY2(plugins.contains(id), qPrintable(id));
        }
    }
};

int runHidrawTests(int argc, char **argv)
{
    HidrawTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "hidraw_tests.moc"
