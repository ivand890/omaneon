#include "pluginhost.h"
#include "virtualtransport.h"
#include <QJSEngine>
#include <QtTest>

namespace {
QString pluginPath() { return QFINDTESTDATA("../plugins/aula-f75.js"); }
QVariantMap endpoint()
{
    return {{"vendorId", 0x258a}, {"productId", 0x010c}, {"interface", 1},
            {"featureReports", QVariantList{QVariantMap{{"id", 6}, {"length", 520}}}}};
}
QByteArray reply()
{
    return QByteArray::fromHex("06820100010006000300000000cd");
}
QByteArray identification()
{
    QByteArray bytes(520, '\0');
    bytes.replace(0, 7, QByteArray::fromHex("06820100010006"));
    return bytes;
}
QJSValue module(PluginHost &host)
{
    // Exercise module guards even when the host would suppress a failed lifecycle call.
    return host.findChild<QJSEngine *>()->importModule(pluginPath());
}
class IdentificationTransport final : public Transport
{
public:
    VirtualTransport io;
    int failedReads = 0;
    qint64 write(const QByteArray &bytes, QString *error) override
    { return io.write(bytes, error); }
    QByteArray read(int length, int timeout, QString *error) override
    { return io.read(length, timeout, error); }
    qint64 sendFeatureReport(const QByteArray &bytes, QString *error) override
    { return io.sendFeatureReport(bytes, error); }
    QByteArray getFeatureReport(int id, int length, QString *error) override
    {
        if (failedReads > 0) {
            --failedReads;
            io.nextError = "Scripted identification read error";
        }
        return io.getFeatureReport(id, length, error);
    }
};

bool validate(PluginHost &host)
{
    bool accepted = false;
    return host.validateEndpoint(endpoint(), &accepted) && accepted;
}
}

class AulaTests : public QObject
{
    Q_OBJECT
private slots:
    void metadataAndValidate()
    {
        PluginMetadata metadata;
        QString error;
        bool accepted = false;
        QVERIFY2(PluginHost::probe(pluginPath(), &metadata, &error, endpoint(), &accepted),
                 qPrintable(error));
        QVERIFY(accepted);
        QCOMPARE(metadata.name, QString("Aula F75"));
        QCOMPARE(metadata.publisher, QString("Omaneon"));
        QCOMPARE(metadata.type, QString("hid"));
        QCOMPARE(metadata.vendorId, 0x258a);
        QCOMPARE(metadata.productId, 0x010c);
        QCOMPARE(metadata.size, QSize(15, 6));
        QCOMPARE(metadata.refreshIntervalMs, 500);
        QCOMPARE(metadata.ledNames.size(), 80);
        // Independently transcribed by rows from notes section 7; blanks are unused slots.
        const QStringList rows{
            "Esc||F1|F2|F3|F4|F5|F6|F7|F8|F9|F10|F11|F12|",
            "`|1|2|3|4|5|6|7|8|9|0|-|=|Backspace|Delete",
            "Tab|Q|W|E|R|T|Y|U|I|O|P|[|]|\\|Page Up",
            "Caps Lock|A|S|D|F|G|H|J|K|L|;|'||Enter|Page Down",
            "Left Shift|Z|X|C|V|B|N|M|,|.|/|Right Shift||Up|End",
            "Left Ctrl|Left Win|Left Alt|||Space|||Fn|Right Ctrl|||Left|Down|Right"
        };
        QSet<QString> names;
        for (int row = 0; row < 6; ++row) {
            const auto columns = rows[row].split('|');
            QCOMPARE(columns.size(), 15);
            for (int column = 0; column < 15; ++column) {
                if (columns[column].isEmpty()) {
                    QVERIFY(!metadata.ledPositions.contains(QPoint(column, row)));
                    continue;
                }
                const int led = metadata.ledNames.indexOf(columns[column]);
                QVERIFY(led >= 0);
                QCOMPARE(metadata.ledPositions[led], QPoint(column, row));
                names.insert(columns[column]);
            }
        }
        QCOMPARE(names.size(), 80);
        const QList<QVariantMap> rejected{
            {{"vendorId", 0x258b}}, {{"productId", 0x0049}}, {{"productId", 0x0016}},
            {{"interface", 0}}, {{"interface", 2}}, {{"featureReports", QVariantList{}}},
            {{"featureReports", QVariantList{QVariantMap{{"id", 6}, {"length", 519}}}}},
            {{"featureReports", QVariantList{QVariantMap{{"id", 6}, {"length", 521}}}}},
            {{"featureReports", QVariantList{QVariantMap{{"id", 5}, {"length", 520}}}}}
        };
        for (const auto &changes : rejected) {
            VirtualTransport io;
            PluginHost host(&io);
            QVERIFY(host.load(pluginPath()));
            auto candidate = endpoint();
            for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
                candidate.insert(it.key(), it.value());
            }
            QVERIFY(host.validateEndpoint(candidate, &accepted));
            QVERIFY(!accepted);
            QVERIFY(!host.initialize());
            QVERIFY(io.packets.isEmpty());
        }
        VirtualTransport io;
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        auto missing = endpoint();
        missing.remove("featureReports");
        QVERIFY(host.validateEndpoint(missing, &accepted));
        QVERIFY(!accepted);
        QVERIFY(io.packets.isEmpty());
    }

    void noWriteBeforeValidation()
    {
        VirtualTransport io;
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(!module(host).property("Render").call().isError());
        QVERIFY(!host.initialize());
        QVERIFY(io.packets.isEmpty());
    }

    void framesAndShutdown_data()
    {
        QTest::addColumn<bool>("suspending");
        QTest::newRow("stop") << false;
        QTest::newRow("suspend") << true;
    }
    void framesAndShutdown()
    {
        QFETCH(bool, suspending);
        VirtualTransport io;
        io.featureReplies.enqueue(reply());
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(validate(host));
        QVERIFY(io.packets.isEmpty());
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QVERIFY(module(host).property("Initialize").call().isError());
        QList<QRgb> colors;
        QByteArray frame(520, '\0');
        frame.replace(0, 8, QByteArray::fromHex("0608000001007a01"));
        const QSet<int> unused{6, 23, 29, 41, 47, 65, 71, 75, 76, 84};
        // Every used index gets a distinct color, so swaps and accidental writes to holes are visible.
        for (int index = 0; index < 90; ++index) {
            if (unused.contains(index)) {
                continue;
            }
            colors.append(qRgb(index + 1, index + 2, index + 3));
            frame[8 + 3 * index] = char(index + 1);
            frame[9 + 3 * index] = char(index + 2);
            frame[10 + 3 * index] = char(index + 3);
        }
        for (const auto &key : QList<QPair<QString, int>>{{"Esc", 0}, {"Space", 35}, {"Right", 89}}) {
            const int led = host.metadata().ledNames.indexOf(key.first);
            QVERIFY(led >= 0);
            QCOMPARE(colors[led], qRgb(key.second + 1, key.second + 2, key.second + 3));
        }
        QVERIFY(host.renderFrame(colors));
        QVERIFY(host.renderFrame(colors));
        QVERIFY(host.shutdown(suspending));
        QVERIFY(!module(host).property("Render").call().isError());
        QVERIFY(!module(host).property("Shutdown").call({suspending}).isError());
        // Whole log: identification write, feature read, frames only. No exit or persistent command.
        QCOMPARE(io.packets.size(), 4);
        for (int i = 0; i < io.packets.size(); ++i) {
            const auto &packet = io.packets[i];
            QCOMPARE(packet.timeoutMs, 0);
            if (i == 1) {
                QCOMPARE(packet.kind, VirtualTransport::Packet::GetFeature);
                QCOMPARE(packet.reportId, 6);
                QCOMPARE(packet.length, 521);
                QVERIFY(packet.bytes.isEmpty());
            } else {
                QCOMPARE(packet.kind, VirtualTransport::Packet::SendFeature);
                QCOMPARE(packet.length, 520);
                QCOMPARE(packet.bytes, i == 0 ? identification() : frame);
            }
        }
    }

    void identificationReadRetry_data()
    {
        QTest::addColumn<bool>("firstReadFails");
        QTest::newRow("read error") << true;
        QTest::newRow("empty reply") << false;
    }
    void identificationReadRetry()
    {
        QFETCH(bool, firstReadFails);
        IdentificationTransport transport;
        auto &io = transport.io;
        if (firstReadFails) {
            transport.failedReads = 1;
        } else {
            io.featureReplies.enqueue({});
        }
        io.featureReplies.enqueue(reply());
        PluginHost host(&transport);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(validate(host));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QVERIFY(host.renderFrame(QList<QRgb>(80, qRgb(1, 2, 3))));
        QCOMPARE(io.packets.size(), 4);
        QCOMPARE(io.packets[0].kind, VirtualTransport::Packet::SendFeature);
        QCOMPARE(io.packets[0].bytes, identification());
        for (int index : {1, 2}) {
            const auto &packet = io.packets[index];
            QCOMPARE(packet.kind, VirtualTransport::Packet::GetFeature);
            QCOMPARE(packet.reportId, 6);
            QCOMPARE(packet.length, 521);
        }
        QCOMPARE(io.packets[3].kind, VirtualTransport::Packet::SendFeature);
        QCOMPARE(io.packets[3].bytes.left(8), QByteArray::fromHex("0608000001007a01"));
    }

    void identificationRefusal_data()
    {
        QTest::addColumn<QByteArray>("response");
        QTest::addColumn<int>("sendCount");
        QTest::addColumn<int>("failedReads");
        QTest::addColumn<int>("expectedReads");
        for (int model : {0xbe, 0xa4, 0x0b, 0xa3, 0x20, 0x05, 0}) {
            auto bytes = reply();
            bytes[13] = char(model);
            QTest::newRow(qPrintable(QString("model %1").arg(model))) << bytes << 520 << 0 << 1;
        }
        QTest::newRow("empty") << QByteArray{} << 520 << 0 << 2;
        QTest::newRow("short") << reply().left(13) << 520 << 0 << 1;
        QTest::newRow("oversize") << reply().leftJustified(521, '\0') << 520 << 0 << 1;
        auto wrongId = reply();
        wrongId[0] = 5;
        QTest::newRow("wrong report ID") << wrongId << 520 << 0 << 1;
        QTest::newRow("short write") << reply() << 519 << 0 << 0;
        QTest::newRow("send error") << reply() << -1 << 0 << 0;
        QTest::newRow("read errors") << reply() << 520 << 2 << 2;
    }
    void identificationRefusal()
    {
        QFETCH(QByteArray, response);
        QFETCH(int, sendCount);
        QFETCH(int, failedReads);
        QFETCH(int, expectedReads);
        IdentificationTransport transport;
        auto &io = transport.io;
        io.featureReplies.enqueue(response);
        transport.failedReads = failedReads;
        if (sendCount < 0) {
            io.nextError = "Scripted identification write error";
        } else {
            io.featureResults.enqueue(sendCount);
        }
        PluginHost host(&transport);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(validate(host));
        QVERIFY(!host.initialize());
        const int operations = 1 + expectedReads;
        QCOMPARE(io.packets.size(), operations);
        QCOMPARE(io.packets[0].kind, VirtualTransport::Packet::SendFeature);
        QCOMPARE(io.packets[0].bytes, identification());
        for (int index = 1; index < operations; ++index) {
            QCOMPARE(io.packets[index].kind, VirtualTransport::Packet::GetFeature);
        }
        QVERIFY(host.failed());
        QVERIFY(!host.renderFrame(QList<QRgb>(80, qRgb(1, 2, 3))));
        QVERIFY(!host.shutdown(false));
        QVERIFY(!module(host).property("Render").call().isError());
        QVERIFY(!module(host).property("Shutdown").call({false}).isError());
        QVERIFY(module(host).property("Initialize").call().isError());
        QCOMPARE(io.packets.size(), operations);
    }

    void shortFramePoisonsSession()
    {
        VirtualTransport io;
        io.featureReplies.enqueue(reply().leftJustified(520, '\0'));
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(validate(host));
        QVERIFY(host.initialize());
        io.featureResults.enqueue(519);
        QVERIFY(!host.renderFrame(QList<QRgb>(80, qRgb(1, 2, 3))));
        QVERIFY(host.error().contains("short frame write"));
        QVERIFY(!module(host).property("Render").call().isError());
        QVERIFY(!module(host).property("Shutdown").call({true}).isError());
        QCOMPARE(io.packets.size(), 3);
    }
};

int runAulaTests(int argc, char **argv)
{
    AulaTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "aula_tests.moc"
