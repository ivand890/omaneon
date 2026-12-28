#include "pluginhost.h"
#include "virtualtransport.h"
#include <QElapsedTimer>
#include <QJSEngine>
#include <QSignalSpy>
#include <QThread>
#include <QtTest>

namespace {
QString pluginPath() { return QFINDTESTDATA("../plugins/logitech-g502-hero.js"); }
QByteArray bytes(std::initializer_list<int> values)
{
    QByteArray result;
    for (int value : values) result.append(char(value));
    return result;
}
QByteArray report(int feature, int fn, const QByteArray &params = {}, bool longReport = false)
{
    auto result = bytes({longReport ? 0x11 : 0x10, 0xff, feature, (fn << 4) | 0xa}) + params;
    result.resize(longReport ? 20 : 7, '\0');
    return result;
}
struct Exchange { QByteArray request; QByteArray reply; };
QList<Exchange> initialization()
{
    // Deliberately different indices from the notes, and Logo before Primary.
    return {
        {report(0, 1, bytes({0, 0, 0x5a})), report(0, 1, bytes({4, 2, 0x5a}))},
        {report(0, 0, bytes({0, 3})), report(0, 0, bytes({9}))},
        {report(9, 0), report(9, 0, bytes({1, 0, 0, 0, 0, 0, 8, 0xc0, 0x8b}), true)},
        {report(0, 0, bytes({0, 5})), report(0, 0, bytes({7}))},
        {report(7, 0), report(7, 0, bytes({22}))},
        {report(7, 1), report(7, 1, "G502 HERO Gaming", true)},
        {report(7, 1, bytes({16})), report(7, 1, " Mouse", true)},
        {report(7, 2), report(7, 2, bytes({3}))},
        {report(0, 0, bytes({0x80, 0x70})), report(0, 0, bytes({6}))},
        {report(6, 0), report(6, 0, bytes({2, 0, 0, 0, 0}), true)},
        {report(6, 1), report(6, 1, bytes({0, 0, 2, 2, 0}), true)},
        {report(6, 2), report(6, 2, bytes({0, 0, 0, 2, 0, 1, 0, 0}), true)},
        {report(6, 2, bytes({0, 1})), report(6, 2, bytes({0, 1, 0, 1, 0, 1, 0, 0}), true)},
        {report(6, 1, bytes({1})), report(6, 1, bytes({1, 0, 1, 3, 0}), true)},
        {report(6, 2, bytes({1, 0})), report(6, 2, bytes({1, 0, 0, 0, 0, 1, 0, 0}), true)},
        {report(6, 2, bytes({1, 1})), report(6, 2, bytes({1, 1, 0, 2, 0, 1, 0, 0}), true)},
        {report(6, 2, bytes({1, 2})), report(6, 2, bytes({1, 2, 0, 1, 0, 5, 0, 0}), true)},
        {report(6, 8, bytes({1})), report(6, 8)}
    };
}
void script(VirtualTransport &io, const QList<Exchange> &exchanges)
{
    for (const auto &exchange : exchanges) io.replies.enqueue(exchange.reply);
}
QList<QByteArray> writes(const VirtualTransport &io)
{
    QList<QByteArray> result;
    for (const auto &packet : io.packets)
        if (packet.kind == VirtualTransport::Packet::Write) result.append(packet.bytes);
    return result;
}
}

class LogitechTests : public QObject
{
    Q_OBJECT
private slots:
    void metadataAndValidate()
    {
        PluginMetadata metadata;
        QString error;
        bool accepted = false;
        QVariantMap endpoint{{"vendorId", 0x046d}, {"productId", 0xc08b}, {"interface", 1},
                             {"usagePage", 1}, {"usage", 6}};
        QVERIFY2(PluginHost::probe(pluginPath(), &metadata, &error, endpoint, &accepted), qPrintable(error));
        QVERIFY(accepted);
        QCOMPARE(metadata.type, QString("hid"));
        QCOMPARE(metadata.vendorId, 0x046d);
        QCOMPARE(metadata.productId, 0xc08b);
        QCOMPARE(metadata.size, QSize(2, 1));
        QCOMPARE(metadata.ledNames, QStringList({"Primary", "Logo"}));
        endpoint["interface"] = 0;
        QVERIFY(PluginHost::probe(pluginPath(), &metadata, &error, endpoint, &accepted));
        QVERIFY(!accepted);
        endpoint["interface"] = 1;
        endpoint["productId"] = 0xc08c;
        QVERIFY(PluginHost::probe(pluginPath(), &metadata, &error, endpoint, &accepted));
        QVERIFY(!accepted);
        endpoint["productId"] = 0xc08b;
        endpoint["vendorId"] = 0x1234;
        QVERIFY(PluginHost::probe(pluginPath(), &metadata, &error, endpoint, &accepted));
        QVERIFY(!accepted);
    }

    void initializeFrameCadenceAndShutdown()
    {
        VirtualTransport io;
        const auto exchanges = initialization();
        script(io, exchanges);
        PluginHost host(&io);
        QSignalSpy messages(&host, &PluginHost::messageLogged);
        QVERIFY(host.load(pluginPath()));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QCOMPARE(messages.size(), 0);
        auto sent = writes(io);
        QCOMPARE(sent.size(), exchanges.size());
        for (int i = 0; i < sent.size(); ++i) QCOMPARE(sent[i], exchanges[i].request);
        const QList<QRgb> colors{qRgb(0x12, 0x34, 0x56), qRgb(0xab, 0xcd, 0xef)};
        auto frame = [&] {
            io.replies.enqueue(report(6, 3));
            io.replies.enqueue(report(6, 3, {}, true));
            return host.renderFrame(colors);
        };
        QVERIFY2(frame(), qPrintable(host.error()));
        const auto primary = QByteArray::fromHex("11ff063a01021234560200000000000000000000");
        const auto logo = QByteArray::fromHex("11ff063a0001abcdef0000000000000000000000");
        sent = writes(io);
        QCOMPARE(sent[sent.size() - 2], primary);
        QCOMPARE(sent.last(), logo);
        for (int call = 0; call < 89; ++call) QVERIFY(host.renderFrame(colors));
        QCOMPARE(writes(io), sent);
        QVERIFY(frame());
        QCOMPARE(writes(io).size(), sent.size() + 2);
        QCOMPARE(writes(io).last(), logo);
        // A change in just Primary must not resend Logo.
        io.replies.enqueue(report(6, 3));
        QVERIFY(host.renderFrame({qRgb(1, 2, 3), colors[1]}));
        QCOMPARE(writes(io).size(), sent.size() + 3);
        io.replies.enqueue(report(6, 8));
        const auto before = writes(io).size();
        QVERIFY(host.shutdown(true));
        QCOMPARE(writes(io).size(), before + 1);
        QCOMPARE(writes(io).last(), report(6, 8));
        for (const auto &packet : io.packets) {
            QVERIFY(packet.kind == VirtualTransport::Packet::Write || packet.kind == VirtualTransport::Packet::Read);
            if (packet.kind == VirtualTransport::Packet::Read) {
                QVERIFY(packet.timeoutMs > 0 && packet.timeoutMs <= 5);
                continue;
            }
            const auto &b = packet.bytes;
            const int feature = quint8(b[2]), fn = quint8(b[3]) >> 4;
            QCOMPARE(quint8(b[1]), 0xff);
            QCOMPARE(quint8(b[3]) & 15, 0xa);
            QVERIFY((feature == 0 && (fn == 0 || fn == 1)) || (feature == 9 && fn == 0)
                || (feature == 7 && fn <= 2) || (feature == 6 && (fn <= 3 || fn == 8)));
            if (feature == 0 && fn == 0)
                QVERIFY(b.mid(4, 2) == bytes({0, 3}) || b.mid(4, 2) == bytes({0, 5})
                    || b.mid(4, 2) == bytes({0x80, 0x70}));
            if (feature == 6 && fn == 3) {
                QCOMPARE(b.size(), 20);
                QCOMPARE(b[16], char(0));
            }
        }
    }

    void refusal_data()
    {
        QTest::addColumn<int>("step");
        QTest::addColumn<QByteArray>("reply");
        QTest::newRow("model") << 2 << report(9, 0, bytes({1, 0, 0, 0, 0, 0, 8, 0xc0, 0x8c}), true);
        QTest::newRow("name") << 5 << report(7, 1, "G502 FAKE Gaming", true);
        QTest::newRow("absent-lighting") << 8 << report(0, 0);
        QTest::newRow("hidpp1-error") << 0 << bytes({0x10, 0xff, 0x8f, 0, 0x1a, 1, 0});
        QTest::newRow("ping-echo") << 0 << report(0, 1, bytes({4, 2, 0x59}));
        QTest::newRow("protocol-major") << 0 << report(0, 1, bytes({1, 0, 0x5a}));
        QTest::newRow("three-zones") << 9 << report(6, 0, bytes({3, 0, 0, 0, 0}), true);
        QTest::newRow("missing-fixed") << 12 << report(6, 2, bytes({0, 1, 0, 2, 0, 1, 0, 0}), true);
        QTest::newRow("timeout") << 0 << QByteArray();
        QTest::newRow("type") << 7 << report(7, 2, bytes({1}));
        QTest::newRow("wrong-zone") << 10 << report(6, 1, bytes({0, 0, 3, 2, 0}), true);
        QTest::newRow("effect-echo") << 11 << report(6, 2, bytes({1, 0, 0, 1, 0, 5, 0, 0}), true);
        QTest::newRow("hidpp2-error") << 0 << bytes({0x10, 0xff, 0xff, 0, 0x1a, 9, 0});
    }
    void refusal()
    {
        QFETCH(int, step);
        QFETCH(QByteArray, reply);
        VirtualTransport io;
        auto exchanges = initialization();
        exchanges[step].reply = reply;
        script(io, exchanges.mid(0, step + 1));
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QElapsedTimer timer; timer.start();
        QVERIFY(!host.initialize());
        QVERIFY2(timer.elapsed() < 500, qPrintable(host.error()));
        QVERIFY(!host.error().isEmpty());
        const auto sent = writes(io);
        QCOMPARE(sent.size(), step + 1);
        for (int i = 0; i <= step; ++i) QCOMPARE(sent[i], exchanges[i].request);
        QVERIFY(!host.renderFrame({qRgb(1, 2, 3), qRgb(4, 5, 6)}));
        host.shutdown(false);
        QCOMPARE(writes(io), sent);
    }

    void interleavedReportsAndBusyRetry()
    {
        VirtualTransport io;
        io.replies.enqueue(bytes({1, 0, 4, 0, 0, 0, 0, 0}));
        io.replies.enqueue(report(0, 1, bytes({4, 2, 0x5a})).replace(3, 1, bytes({0x10})));
        io.replies.enqueue(report(0, 1, bytes({4, 2, 0x5a})).replace(1, 1, bytes({1})));
        io.replies.enqueue(bytes({0x10, 0xff, 0xff, 0, 0x1a, 8, 0}));
        auto exchanges = initialization();
        // Short request answered in a long report.
        exchanges[0].reply = report(0, 1, bytes({4, 2, 0x5a}), true);
        script(io, exchanges);
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QCOMPARE(writes(io).size(), exchanges.size() + 1);
        QCOMPARE(writes(io)[0], exchanges[0].request);
        QCOMPARE(writes(io)[1], exchanges[0].request);
        io.replies.enqueue(report(6, 8));
        QVERIFY(host.shutdown(false));
    }

    void busyIsBounded()
    {
        VirtualTransport io;
        for (int i = 0; i < 5; ++i) io.replies.enqueue(bytes({0x10, 0xff, 0xff, 0, 0x1a, 8, 0}));
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(!host.initialize());
        QCOMPARE(writes(io).size(), 4);
        QCOMPARE(io.replies.size(), 1);
    }

    void renderFailureReleasesControl()
    {
        VirtualTransport io;
        script(io, initialization());
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        const auto before = writes(io).size();
        // The first zone write is rejected with a hardware error.
        io.replies.enqueue(bytes({0x10, 0xff, 0xff, 6, 0x3a, 4, 0}));
        io.replies.enqueue(report(6, 8));
        QVERIFY(!host.renderFrame({qRgb(1, 2, 3), qRgb(4, 5, 6)}));
        const auto sent = writes(io);
        QCOMPARE(sent.size(), before + 2);
        QCOMPARE(sent.last(), report(6, 8));
        // The failed host skips Shutdown; nothing more may be sent.
        host.shutdown(false);
        QCOMPARE(writes(io), sent);
    }

    void takeoverFailureReleasesControl_data()
    {
        QTest::addColumn<QByteArray>("takeoverReply");
        QTest::addColumn<QByteArray>("releaseReply");
        QTest::addColumn<QString>("expectedError");
        QTest::newRow("timeout") << QByteArray() << QByteArray()
                                 << QStringLiteral("HID++ request timed out");
        QTest::newRow("hidpp-error") << bytes({0x10, 0xff, 0xff, 6, 0x8a, 4, 0})
                                     << report(6, 8)
                                     << QStringLiteral("HID++ request rejected");
        // Release timing out must be swallowed so the original takeover error surfaces.
        QTest::newRow("release-failure-swallowed") << bytes({0x10, 0xff, 0xff, 6, 0x8a, 4, 0})
                                                   << QByteArray()
                                                   << QStringLiteral("HID++ request rejected");
    }
    void takeoverFailureReleasesControl()
    {
        QFETCH(QByteArray, takeoverReply);
        QFETCH(QByteArray, releaseReply);
        QFETCH(QString, expectedError);
        VirtualTransport io;
        const auto exchanges = initialization();
        script(io, exchanges.mid(0, exchanges.size() - 1));
        if (!takeoverReply.isEmpty()) io.replies.enqueue(takeoverReply);
        if (!releaseReply.isEmpty()) io.replies.enqueue(releaseReply);
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(!host.initialize());
        QVERIFY2(host.error().contains(expectedError), qPrintable(host.error()));
        const auto sent = writes(io);
        QCOMPARE(sent.size(), exchanges.size() + 1);
        for (int i = 0; i < exchanges.size(); ++i) QCOMPARE(sent[i], exchanges[i].request);
        QCOMPARE(sent.last(), report(6, 8));
        QVERIFY(!host.renderFrame({qRgb(1, 2, 3), qRgb(4, 5, 6)}));
        // Initialize failed and cleanup already released; Shutdown must send nothing more.
        QVERIFY(!host.shutdown(false));
        QCOMPARE(writes(io), sent);
    }

    void takeoverReleaseClearsExpiredInitGate()
    {
        // Stall the first read after takeover past the 800 ms init gate so cleanup
        // would time out before writing unless Initialize clears the gate first.
        class StalledTakeoverTransport final : public Transport
        {
        public:
            VirtualTransport inner;
            bool armed = false;
            bool stalled = false;
            qint64 write(const QByteArray &packet, QString *error) override
            {
                if (packet == report(6, 8, bytes({1}))) armed = true;
                return inner.write(packet, error);
            }
            QByteArray read(int length, int timeoutMs, QString *error) override
            {
                if (armed && !stalled) {
                    stalled = true;
                    QThread::msleep(820);
                    return {};
                }
                return inner.read(length, timeoutMs, error);
            }
            qint64 sendFeatureReport(const QByteArray &packet, QString *error) override
            {
                return inner.sendFeatureReport(packet, error);
            }
            QByteArray getFeatureReport(int reportId, int length, QString *error) override
            {
                return inner.getFeatureReport(reportId, length, error);
            }
        } io;
        const auto exchanges = initialization();
        script(io.inner, exchanges.mid(0, exchanges.size() - 1));
        io.inner.replies.enqueue(report(6, 8));
        // Give the host enough budget for the simulated 820 ms stall plus release.
        PluginHost host(&io, 2000);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(!host.initialize());
        QVERIFY2(host.error().contains(QStringLiteral("HID++ request timed out")),
                 qPrintable(host.error()));
        const auto sent = writes(io.inner);
        QCOMPARE(sent.size(), exchanges.size() + 1);
        for (int i = 0; i < exchanges.size(); ++i) QCOMPARE(sent[i], exchanges[i].request);
        QCOMPARE(sent.last(), report(6, 8));
        QVERIFY(!host.shutdown(false));
        QCOMPARE(writes(io.inner), sent);
    }

    void shutdownWithoutTakeover()
    {
        VirtualTransport io;
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(!host.shutdown(false));
        QVERIFY(io.packets.isEmpty());
        // The host skips uninitialized HID cleanup; exercise the export itself too.
        QJSEngine engine;
        const auto module = engine.importModule(pluginPath());
        QVERIFY(!module.isError());
        const auto result = module.property("Shutdown").call({QJSValue(false)});
        QVERIFY(!result.isError());
    }
};
int runLogitechTests(int argc, char **argv)
{
    LogitechTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "logitech_tests.moc"
