#include "layout.h"
#include "pluginhost.h"
#include "sampler.h"
#include "virtualtransport.h"
#include <QElapsedTimer>
#include <QImage>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QtTest>
#include <cmath>

namespace {
QString pluginPath()
{
    return QFINDTESTDATA("../plugins/msi-mystic-light.js");
}

QByteArray stateImage(int seed = 17)
{
    QByteArray image(185, '\0');
    for (int i = 1; i < 184; ++i) {
        image[i] = char((i * 7 + seed) % 256);
    }
    image[0] = char(0x52);
    image[184] = 1;
    return image;
}

QByteArray query(int command)
{
    QByteArray packet(64, char(0xcc));
    packet[0] = 1;
    packet[1] = char(command);
    return packet;
}

QByteArray versionReply(int version)
{
    QByteArray reply(64, '\0');
    reply[2] = char(version);
    return reply;
}

QByteArray expectedEntry()
{
    // Independently transcribed from notes 5.2 as complete standard/ARGB/Corsair blocks.
    QByteArray image(185, '\0');
    image[0] = char(0x52);
    const QList<int> standardStarts{1, 11, 21, 64, 74, 84, 94, 104, 114, 124,
                                   134, 144, 154, 164, 174};
    for (int base : standardStarts) {
        QByteArray block = QByteArray::fromHex("01000000280000008000");
        if (base == 1) {
            block[4] = char(0x08);
        } else if (base == 11 || base == 21 || base == 174) {
            block[4] = char(0x2a);
        } else if (base == 74) {
            block = QByteArray::fromHex("25000000a9000000bf00");
        }
        image.replace(base, block.size(), block);
    }
    const auto argb = QByteArray::fromHex("0100000029000000800028");
    image.replace(31, argb.size(), argb);
    image.replace(42, argb.size(), argb);
    const auto corsair = QByteArray::fromHex("0100000029000000820078");
    image.replace(53, corsair.size(), corsair);
    return image;
}

void script(VirtualTransport &io, const QByteArray &state = stateImage())
{
    io.featureReplies.enqueue(state);
    io.featureReplies.enqueue(expectedEntry());
    io.replies.enqueue(versionReply(0x12));
    io.replies.enqueue(versionReply(0x34));
}

QList<QRgb> pattern(int count)
{
    QList<QRgb> colors;
    for (int i = 0; i < count; ++i) {
        colors.append(qRgb((i * 3 + 1) % 256, (i * 5 + 2) % 256, (i * 7 + 3) % 256));
    }
    return colors;
}

QByteArray expectedFrame(const QList<QRgb> &colors, int rainbow1, int rainbow2, int corsair)
{
    QByteArray image(725, '\0');
    image.replace(0, 5, QByteArray::fromHex("5325060000"));
    // Notes 5.4 byte starts, deliberately independent of the plugin's slot table.
    const QList<int> starts{5, 23, 41, 47, 167, 287};
    const QList<int> counts{6, 6, 1, rainbow1, rainbow2, corsair};
    int source = 0;
    for (int zone = 0; zone < counts.size(); ++zone) {
        for (int led = 0; led < counts[zone]; ++led) {
            const auto rgb = colors[source++];
            image[starts[zone] + led * 3] = char(qRed(rgb));
            image[starts[zone] + led * 3 + 1] = char(qGreen(rgb));
            image[starts[zone] + led * 3 + 2] = char(qBlue(rgb));
        }
    }
    return image;
}

QVariantMap endpoint()
{
    return {{"vendorId", 0x1462}, {"productId", 0x7d30}, {"usagePage", 1},
            {"usage", 0}, {"collection", 0}, {"interface", 0}};
}

QJsonObject deviceJson(const PluginMetadata &metadata, const QString &id = QStringLiteral("msi:0"))
{
    QJsonArray leds;
    for (qsizetype i = 0; i < metadata.ledNames.size(); ++i) {
        const auto pos = metadata.ledPositions[i];
        leds.append(QJsonObject{{"name", metadata.ledNames[i]}, {"x", pos.x()}, {"y", pos.y()}});
    }
    QJsonArray zones;
    for (const auto &zone : metadata.zones) {
        QJsonArray zoneLeds;
        for (int index : zone.leds) {
            zoneLeds.append(index);
        }
        QJsonArray zonePositions;
        for (const auto &pos : zone.positions) {
            zonePositions.append(QJsonArray{pos.x(), pos.y()});
        }
        zones.append(QJsonObject{
            {"id", zone.id}, {"name", zone.name},
            {"size", QJsonArray{zone.size.width(), zone.size.height()}},
            {"leds", zoneLeds}, {"positions", zonePositions}
        });
    }
    return QJsonObject{
        {"id", id},
        {"size", QJsonArray{metadata.size.width(), metadata.size.height()}},
        {"leds", leds},
        {"zones", zones}
    };
}

void verifyMsiZones(const PluginMetadata &metadata, int rainbow1, int rainbow2, int corsair)
{
    const QStringList expectedIds{"onboard", "pipe1", "jrgb1", "jrainbow1", "jrainbow2", "jcorsair"};
    const QStringList expectedNames{"Onboard", "PIPE1", "JRGB1", "JRAINBOW1", "JRAINBOW2", "JCORSAIR"};
    const QList<int> expectedCounts{6, 6, 1, rainbow1, rainbow2, corsair};
    QCOMPARE(metadata.zones.size(), 6);
    QVector<int> coverage(metadata.ledNames.size(), 0);
    int offset = 0;
    int row = 0;
    for (int z = 0; z < 6; ++z) {
        const auto &zone = metadata.zones[z];
        QCOMPARE(zone.id, expectedIds[z]);
        QCOMPARE(zone.name, expectedNames[z]);
        QCOMPARE(zone.size, QSize(qMax(1, expectedCounts[z]), 1));
        QCOMPARE(zone.leds.size(), expectedCounts[z]);
        QCOMPARE(zone.positions.size(), expectedCounts[z]);
        for (int i = 0; i < expectedCounts[z]; ++i) {
            const int ledIndex = zone.leds[i];
            QCOMPARE(ledIndex, offset + i);
            QCOMPARE(zone.positions[i], QPoint(i, 0));
            QCOMPARE(metadata.ledPositions[ledIndex], QPoint(i, row));
            ++coverage[ledIndex];
        }
        if (expectedCounts[z] > 0) {
            ++row;
        }
        offset += expectedCounts[z];
    }
    QCOMPARE(metadata.ledNames.size(), offset);
    for (int count : coverage) {
        QCOMPARE(count, 1);
    }
}

QImage gradientCanvas()
{
    QImage image(320, 200, QImage::Format_RGB32);
    for (int y = 0; y < image.height(); ++y) {
        auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const int r = x * 255 / (image.width() - 1);
            const int g = y * 255 / (image.height() - 1);
            const int b = 255 - r;
            line[x] = qRgb(r, g, b);
        }
    }
    return image;
}

QJSValue module(PluginHost &host)
{
    // Bypass host lifecycle suppression to exercise the plugin's own poison/stopped guards too.
    return host.findChild<QJSEngine *>()->importModule(pluginPath());
}

class ScriptedTransport final : public Transport
{
public:
    VirtualTransport io;
    QQueue<qint64> writeResults;
    int failAt = -1;
    int operations = 0;

    qint64 write(const QByteArray &bytes, QString *error) override
    {
        arm();
        const auto result = io.write(bytes, error);
        return result < 0 || writeResults.isEmpty() ? result : writeResults.dequeue();
    }

    QByteArray read(int length, int timeout, QString *error) override
    {
        arm();
        return io.read(length, timeout, error);
    }

    qint64 sendFeatureReport(const QByteArray &bytes, QString *error) override
    {
        arm();
        return io.sendFeatureReport(bytes, error);
    }

    QByteArray getFeatureReport(int id, int length, QString *error) override
    {
        arm();
        return io.getFeatureReport(id, length, error);
    }

private:
    void arm()
    {
        if (operations++ == failAt) {
            io.nextError = "Scripted transport error";
        }
    }
};
}

class MsiTests : public QObject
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
        QCOMPARE(metadata.name, QString("MSI MPG Z690 CARBON WIFI (Mystic Light)"));
        QCOMPARE(metadata.publisher, QString("Omaneon"));
        QCOMPARE(metadata.type, QString("hid"));
        QCOMPARE(metadata.vendorId, 0x1462);
        QCOMPARE(metadata.productId, 0x7d30);
        QCOMPARE(metadata.size, QSize(6, 3));
        QCOMPARE(metadata.ledNames.size(), 13);
        QCOMPARE(metadata.ledNames.first(), QString("Onboard 1"));
        QCOMPARE(metadata.ledNames[11], QString("PIPE1 6"));
        QCOMPARE(metadata.ledNames.last(), QString("JRGB1"));
        QCOMPARE(metadata.ledPositions.last(), QPoint(0, 2));
        QCOMPARE(metadata.parameters.size(), 4);
        const auto rate = metadata.parameters[3];
        QCOMPARE(rate.value("property").toString(), QString("updatesPerSecond"));
        QCOMPARE(rate.value("label").toString(), QString("Updates per second"));
        QCOMPARE(rate.value("type").toString(), QString("number"));
        QCOMPARE(rate.value("default").toInt(), 30);
        QCOMPARE(rate.value("min").toInt(), 1);
        QCOMPARE(rate.value("max").toInt(), 30);
        QCOMPARE(rate.value("step").toInt(), 1);
        const QStringList properties{"jrainbow1Leds", "jrainbow2Leds", "jcorsairLeds"};
        const QStringList labels{"JRAINBOW1 LEDs", "JRAINBOW2 LEDs", "JCORSAIR LEDs"};
        for (int i = 0; i < 3; ++i) {
            const auto spec = metadata.parameters[i];
            QCOMPARE(spec.value("property").toString(), properties[i]);
            QCOMPARE(spec.value("label").toString(), labels[i]);
            QCOMPARE(spec.value("type").toString(), QString("number"));
            QCOMPARE(spec.value("default").toInt(), 0);
            QCOMPARE(spec.value("min").toInt(), 0);
            QCOMPARE(spec.value("max").toInt(), i == 2 ? 120 : 40);
            QCOMPARE(spec.value("step").toInt(), 1);
        }
        const QList<QVariantMap> rejected{
            {{"usagePage", 0xff00}, {"usage", 1}, {"interface", 1}},
            {{"usagePage", 1}, {"usage", 1}, {"interface", 2}},
            {{"usagePage", 0}}, {{"collection", 1}}, {{"vendorId", 0x1463}},
            {{"productId", 0x7d31}}
        };
        for (const auto &overrides : rejected) {
            auto candidate = endpoint();
            for (auto it = overrides.cbegin(); it != overrides.cend(); ++it) {
                candidate.insert(it.key(), it.value());
            }
            QVERIFY(PluginHost::probe(pluginPath(), &metadata, &error, candidate, &accepted));
            QVERIFY(!accepted);
        }
        QVERIFY(PluginHost::probe(pluginPath(), &metadata, &error, {}, &accepted));
        QVERIFY(!accepted);
        auto otherInterface = endpoint();
        otherInterface["interface"] = 3;
        QVERIFY(PluginHost::probe(pluginPath(), &metadata, &error, otherInterface, &accepted));
        QVERIFY(accepted); // No guessed interface restriction; first collection is the documented selector.
    }

    void initialReadRefusal_data()
    {
        QTest::addColumn<QByteArray>("reply");
        QTest::addColumn<bool>("transportError");
        QTest::newRow("184 bytes") << stateImage().left(184) << false;
        QTest::newRow("186 bytes") << (stateImage() + '\0') << false;
        auto duplicate = stateImage();
        duplicate.prepend(char(0x52));
        QTest::newRow("duplicated ID") << duplicate << false;
        auto wrong = stateImage();
        wrong[0] = char(0x53);
        QTest::newRow("wrong ID") << wrong << false;
        QTest::newRow("timeout") << QByteArray() << false;
        QTest::newRow("transport error") << stateImage() << true;
    }

    void initialReadRefusal()
    {
        QFETCH(QByteArray, reply);
        QFETCH(bool, transportError);
        VirtualTransport io;
        io.featureReplies.enqueue(reply);
        if (transportError) {
            io.nextError = "Scripted read error";
        }
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(!host.initialize());
        QVERIFY(host.failed());
        QCOMPARE(io.packets.size(), 1);
        QCOMPARE(io.packets[0].kind, VirtualTransport::Packet::GetFeature);
        QCOMPARE(io.packets[0].length, 186);
        QCOMPARE(io.packets[0].reportId, 0x52);
        QVERIFY(!host.shutdown(false));
        QVERIFY(!host.renderFrame(pattern(13)));
        QVERIFY(!module(host).property("Shutdown").call({false}).isError());
        QVERIFY(!module(host).property("Render").call().isError());
        QCOMPARE(io.packets.size(), 1);
    }

    void initializeQueriesAndTemplate_data()
    {
        QTest::addColumn<bool>("timeout");
        QTest::newRow("firmware replies") << false;
        QTest::newRow("firmware timeouts") << true;
    }

    void initializeQueriesAndTemplate()
    {
        QFETCH(bool, timeout);
        VirtualTransport io;
        script(io);
        if (timeout) {
            io.replies.clear();
        }
        PluginHost host(&io);
        QSignalSpy messages(&host, &PluginHost::messageLogged);
        QVERIFY(host.load(pluginPath()));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QCOMPARE(messages.size(), 2);
        QVERIFY(messages[0][0].toString().contains(timeout ? "timed out" : "1.2"));
        QVERIFY(messages[1][0].toString().contains(timeout ? "timed out" : "3.4"));
        QCOMPARE(io.packets.size(), 7);
        QCOMPARE(io.packets[0].kind, VirtualTransport::Packet::GetFeature);
        QCOMPARE(io.packets[0].reportId, 0x52);
        QCOMPARE(io.packets[0].length, 186);
        for (int i : {1, 3}) {
            QCOMPARE(io.packets[i].kind, VirtualTransport::Packet::Write);
            QCOMPARE(io.packets[i].length, 64);
            QCOMPARE(io.packets[i].bytes, query(i == 1 ? 0xb0 : 0xb6));
            QCOMPARE(io.packets[i + 1].kind, VirtualTransport::Packet::Read);
            QCOMPARE(io.packets[i + 1].length, 64);
            QCOMPARE(io.packets[i + 1].timeoutMs, 100);
        }
        QCOMPARE(io.packets[5].kind, VirtualTransport::Packet::SendFeature);
        QCOMPARE(io.packets[5].length, 185);
        QCOMPARE(io.packets[5].bytes, expectedEntry());
        QCOMPARE(uchar(io.packets[5].bytes[184]), 0);
        QCOMPARE(io.packets[6].kind, VirtualTransport::Packet::GetFeature);
        QCOMPARE(io.packets[6].reportId, 0x52);
        QCOMPARE(io.packets[6].length, 186);
        QVERIFY(io.featureReplies.isEmpty());
    }

    void initializeDirectReadback_data()
    {
        QTest::addColumn<QByteArray>("firstReadback");
        QTest::addColumn<QByteArray>("secondReadback");
        QTest::addColumn<QString>("error");
        auto nonDirect = stateImage(91);
        nonDirect[74] = char(0x01);
        auto wrongId = expectedEntry();
        wrongId[0] = char(0x53);
        QTest::newRow("holds on retry") << nonDirect << expectedEntry() << QString();
        QTest::newRow("fails twice") << nonDirect << nonDirect
            << QString("direct mode did not hold after retry (master byte 0x01, expected 0x25)");
        QTest::newRow("short readback") << expectedEntry().left(184) << QByteArray()
            << QString("requires exactly 185 state bytes");
        QTest::newRow("wrong readback report ID") << wrongId << QByteArray()
            << QString("requires exactly 185 state bytes");
    }

    void initializeDirectReadback()
    {
        QFETCH(QByteArray, firstReadback);
        QFETCH(QByteArray, secondReadback);
        QFETCH(QString, error);
        VirtualTransport io;
        script(io);
        io.featureReplies.last() = firstReadback;
        const bool retry = !secondReadback.isEmpty();
        if (retry) {
            io.featureReplies.enqueue(secondReadback);
        }
        PluginHost host(&io);
        QSignalSpy messages(&host, &PluginHost::messageLogged);
        QVERIFY(host.load(pluginPath()));
        QCOMPARE(host.initialize(), error.isEmpty());
        QCOMPARE(host.failed(), !error.isEmpty());
        const int operations = retry ? 9 : 7;
        QCOMPARE(io.packets.size(), operations);
        for (int i = 5; i < operations; i += 2) {
            QCOMPARE(io.packets[i].kind, VirtualTransport::Packet::SendFeature);
            QCOMPARE(io.packets[i].length, 185);
            QCOMPARE(io.packets[i].bytes, expectedEntry());
            QCOMPARE(uchar(io.packets[i].bytes[184]), 0);
            QCOMPARE(io.packets[i + 1].kind, VirtualTransport::Packet::GetFeature);
            QCOMPARE(io.packets[i + 1].reportId, 0x52);
            QCOMPARE(io.packets[i + 1].length, 186);
        }
        QVERIFY(io.featureReplies.isEmpty());
        QCOMPARE(messages.size(), retry ? 3 : 2);
        if (retry) {
            QVERIFY(messages.last()[0].toString().contains("Retrying entry"));
        }
        const auto colors = pattern(13);
        if (error.isEmpty()) {
            QVERIFY2(host.renderFrame(colors), qPrintable(host.error()));
            QCOMPARE(io.packets.size(), operations + 1);
            QCOMPARE(io.packets.last().kind, VirtualTransport::Packet::SendFeature);
            QCOMPARE(io.packets.last().bytes, expectedFrame(colors, 0, 0, 0));
        } else {
            QVERIFY2(host.error().contains(error), qPrintable(host.error()));
            QVERIFY(!host.renderFrame(colors));
            QVERIFY(!module(host).property("Render").call().isError());
            QVERIFY(!host.shutdown(false));
            QVERIFY(!module(host).property("Shutdown").call({false}).isError());
            QCOMPARE(io.packets.size(), operations);
        }
    }

    void initializeTransferErrors_data()
    {
        QTest::addColumn<int>("operation");
        for (int i = 0; i < 7; ++i) {
            QTest::newRow(qPrintable(QString("operation %1").arg(i))) << i;
        }
    }

    void initializeTransferErrors()
    {
        QFETCH(int, operation);
        ScriptedTransport transport;
        script(transport.io);
        transport.failAt = operation;
        PluginHost host(&transport);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(!host.initialize());
        QVERIFY(host.error().contains("Scripted transport error"));
        QCOMPARE(transport.io.packets.size(), operation + 1);
        QVERIFY(!host.shutdown(true));
        QVERIFY(!module(host).property("Shutdown").call({true}).isError());
        QVERIFY(!module(host).property("Render").call().isError());
        QCOMPARE(transport.io.packets.size(), operation + 1);
    }

    void initializeShortTransfers_data()
    {
        QTest::addColumn<int>("operation");
        QTest::newRow("application query write") << 1;
        QTest::newRow("application reply") << 2;
        QTest::newRow("loader query write") << 3;
        QTest::newRow("loader reply") << 4;
        QTest::newRow("direct entry") << 5;
    }

    void initializeShortTransfers()
    {
        QFETCH(int, operation);
        ScriptedTransport transport;
        auto &io = transport.io;
        script(io);
        if (operation == 1 || operation == 3) {
            if (operation == 3) {
                transport.writeResults.enqueue(64);
            }
            transport.writeResults.enqueue(63);
        } else if (operation == 2 || operation == 4) {
            io.replies[operation == 2 ? 0 : 1] = QByteArray(63, '\0');
        } else {
            io.featureResults.enqueue(184);
        }
        PluginHost host(&transport);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(!host.initialize());
        QVERIFY(host.failed());
        QCOMPARE(io.packets.size(), operation + 1);
        QVERIFY(!module(host).property("Shutdown").call({false}).isError());
        QCOMPARE(io.packets.size(), operation + 1);
    }

    void exactFrame_data()
    {
        QTest::addColumn<int>("rainbow1");
        QTest::addColumn<int>("rainbow2");
        QTest::addColumn<int>("corsair");
        QTest::newRow("zero headers") << 0 << 0 << 0;
        QTest::newRow("partial headers") << 3 << 2 << 5;
        QTest::newRow("all capacities") << 40 << 40 << 120;
    }

    void exactFrame()
    {
        QFETCH(int, rainbow1);
        QFETCH(int, rainbow2);
        QFETCH(int, corsair);
        VirtualTransport io;
        script(io);
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(host.setProperty("updatesPerSecond", 30));
        QVERIFY(host.setProperty("jrainbow1Leds", rainbow1));
        QVERIFY(host.setProperty("jrainbow2Leds", rainbow2));
        QVERIFY(host.setProperty("jcorsairLeds", corsair));
        QVERIFY(host.initialize());
        const auto colors = pattern(13 + rainbow1 + rainbow2 + corsair);
        io.packets.clear();
        QVERIFY2(host.renderFrame(colors), qPrintable(host.error()));
        QCOMPARE(io.packets.size(), 1);
        QCOMPARE(io.packets[0].kind, VirtualTransport::Packet::SendFeature);
        QCOMPARE(io.packets[0].length, 725);
        QCOMPARE(io.packets[0].bytes, expectedFrame(colors, rainbow1, rainbow2, corsair));
        QCOMPARE(io.packets[0].bytes.mid(44, 3), QByteArray(3, '\0'));
        QCOMPARE(io.packets[0].bytes.mid(647), QByteArray(78, '\0'));
        QVERIFY(host.renderFrame(QList<QRgb>(colors.size(), qRgb(0, 0, 0))));
        QCOMPARE(io.packets.size(), 2);
        QCOMPARE(io.packets.last().bytes,
                 expectedFrame(QList<QRgb>(colors.size(), qRgb(0, 0, 0)), rainbow1, rainbow2, corsair));
    }

    void deduplicationAndKeepalive()
    {
        VirtualTransport io;
        script(io);
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(host.setProperty("updatesPerSecond", 30));
        QVERIFY(host.initialize());
        io.packets.clear();
        const auto colors = pattern(13);
        QVERIFY(host.renderFrame(colors));
        for (int cycle = 0; cycle < 3; ++cycle) {
            const auto sent = io.packets.size();
            for (int frame = 1; frame < 60; ++frame) {
                QVERIFY(host.renderFrame(colors));
                QCOMPARE(io.packets.size(), sent);
            }
            QVERIFY(host.renderFrame(colors));
            QCOMPARE(io.packets.size(), sent + 1);
            QCOMPARE(io.packets.last().bytes, io.packets.first().bytes);
        }
        auto changed = colors;
        changed[0] = qRgb(255, 0, 128);
        QVERIFY(host.renderFrame(changed));
        QCOMPARE(io.packets.size(), 5);
        QCOMPARE(io.packets.last().bytes, expectedFrame(changed, 0, 0, 0));
        for (int frame = 1; frame < 60; ++frame) {
            QVERIFY(host.renderFrame(changed));
        }
        QCOMPARE(io.packets.size(), 5);
        QVERIFY(host.renderFrame(changed));
        QCOMPARE(io.packets.size(), 6);
    }

    void parameterChangesRebuildLayout()
    {
        VirtualTransport io;
        script(io);
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(host.setProperty("updatesPerSecond", 30));
        for (const auto &name : {"jrainbow1Leds", "jrainbow2Leds", "jcorsairLeds"}) {
            const int max = QString(name) == "jcorsairLeds" ? 120 : 40;
            for (const QVariant &bad : {QVariant(-1), QVariant(max + 1), QVariant(1.5),
                                        QVariant("2"), QVariant(true)}) {
                QVERIFY(!host.setProperty(name, bad));
            }
        }
        QVERIFY(!host.setProperty("saveToFlash", true));
        QVERIFY(host.initialize());
        QVERIFY(host.renderFrame(pattern(13)));
        QVERIFY(host.setProperty("jrainbow1Leds", 2));
        QVERIFY(host.setProperty("jcorsairLeds", 3));
        QVERIFY(host.renderFrame(pattern(13)));
        QCOMPARE(host.metadata().size, QSize(6, 5));
        QCOMPARE(host.metadata().ledNames.size(), 18);
        QCOMPARE(host.metadata().ledNames[14], QString("JRAINBOW1 2"));
        QCOMPARE(host.metadata().ledPositions[14], QPoint(1, 3));
        QCOMPARE(host.metadata().ledNames[15], QString("JCORSAIR 1"));
        QCOMPARE(host.metadata().ledPositions[15], QPoint(0, 4));
        // Layout changes clear stale colors before the caller submits a matching new frame.
        QCOMPARE(io.packets.last().bytes, expectedFrame(QList<QRgb>(18, qRgb(0, 0, 0)), 2, 0, 3));
        QVERIFY(host.renderFrame(pattern(18)));
        QCOMPARE(io.packets.last().bytes, expectedFrame(pattern(18), 2, 0, 3));
        QVERIFY(host.setProperty("jrainbow1Leds", 0));
        QVERIFY(host.setProperty("jrainbow2Leds", 40));
        QVERIFY(host.setProperty("jcorsairLeds", 0));
        QVERIFY(host.renderFrame(pattern(18)));
        QCOMPARE(host.metadata().size, QSize(40, 4));
        QCOMPARE(host.metadata().ledNames.size(), 53);
        QCOMPARE(host.metadata().ledNames.last(), QString("JRAINBOW2 40"));
        QCOMPARE(host.metadata().ledPositions.last(), QPoint(39, 3));
        QVERIFY(host.renderFrame(pattern(53)));
        QCOMPARE(io.packets.last().bytes, expectedFrame(pattern(53), 0, 40, 0));
    }

    void shutdownRestore_data()
    {
        QTest::addColumn<bool>("suspending");
        QTest::addColumn<bool>("alreadyDirect");
        QTest::newRow("normal") << false << false;
        QTest::newRow("suspending") << true << false;
        QTest::newRow("originally direct") << false << true;
    }

    void shutdownRestore()
    {
        QFETCH(bool, suspending);
        QFETCH(bool, alreadyDirect);
        auto original = stateImage();
        if (alreadyDirect) {
            original[74] = char(0x25);
        }
        VirtualTransport io;
        script(io, original);
        PluginHost host(&io);
        QSignalSpy messages(&host, &PluginHost::messageLogged);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(host.initialize());
        if (alreadyDirect) {
            QVERIFY(messages[0][0].toString().contains("original pixel colors cannot be restored"));
        }
        QVERIFY(host.setProperty("jcorsairLeds", 120));
        QVERIFY(host.renderFrame(pattern(13)));
        QVERIFY(host.renderFrame(pattern(133)));
        auto current = stateImage(91);
        io.featureReplies.enqueue(current);
        io.packets.clear();
        QVERIFY2(host.shutdown(suspending), qPrintable(host.error()));
        QCOMPARE(io.packets.size(), 3);
        QCOMPARE(io.packets[0].kind, VirtualTransport::Packet::GetFeature);
        QCOMPARE(io.packets[0].reportId, 0x52);
        QCOMPARE(io.packets[0].length, 186);
        current[184] = 0;
        original[184] = 0;
        QCOMPARE(io.packets[1].kind, VirtualTransport::Packet::SendFeature);
        QCOMPARE(io.packets[1].bytes, current);
        QCOMPARE(io.packets[2].kind, VirtualTransport::Packet::SendFeature);
        QCOMPARE(io.packets[2].bytes, original);
        QVERIFY(!host.renderFrame(pattern(133)));
        QVERIFY(!module(host).property("Render").call().isError());
        QVERIFY(!module(host).property("Shutdown").call({suspending}).isError());
        QCOMPARE(io.packets.size(), 3);
    }

    void shutdownFailure_data()
    {
        QTest::addColumn<QString>("failure");
        for (const auto &name : {"short read", "extra byte", "wrong ID", "read error",
                                  "first short write", "second short write", "first error", "second error"}) {
            QTest::newRow(name) << QString(name);
        }
    }

    void shutdownFailure()
    {
        QFETCH(QString, failure);
        ScriptedTransport transport;
        auto &io = transport.io;
        script(io);
        PluginHost host(&transport);
        QSignalSpy messages(&host, &PluginHost::messageLogged);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(host.initialize());
        auto reply = stateImage(91);
        if (failure == "short read") {
            reply.chop(1);
        } else if (failure == "extra byte") {
            reply.append('\0');
        } else if (failure == "wrong ID") {
            reply[0] = char(0x53);
        } else if (failure == "read error") {
            transport.failAt = 7;
        } else if (failure == "first error") {
            transport.failAt = 8;
        } else if (failure == "second error") {
            transport.failAt = 9;
        } else {
            if (failure == "second short write") {
                io.featureResults.enqueue(185);
            }
            io.featureResults.enqueue(184);
        }
        io.featureReplies.enqueue(reply);
        io.packets.clear();
        QVERIFY(!host.shutdown(false));
        QVERIFY(host.failed());
        const int attempts = failure.startsWith("second") ? 3 : failure.startsWith("first") ? 2 : 1;
        QCOMPARE(io.packets.size(), attempts);
        if (attempts == 1) {
            QVERIFY(messages.last()[0].toString().contains("restoration was not possible"));
        }
        QVERIFY(!module(host).property("Shutdown").call({false}).isError());
        QVERIFY(!module(host).property("Render").call().isError());
        QCOMPARE(io.packets.size(), attempts);
    }

    void frameFailurePoisonsSession_data()
    {
        QTest::addColumn<bool>("transportError");
        QTest::newRow("short frame") << false;
        QTest::newRow("transport error") << true;
    }

    void frameFailurePoisonsSession()
    {
        QFETCH(bool, transportError);
        VirtualTransport io;
        script(io);
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(host.initialize());
        if (transportError) {
            io.nextError = "Scripted feature error";
        } else {
            io.featureResults.enqueue(724);
        }
        io.packets.clear();
        QVERIFY(!host.renderFrame(pattern(13)));
        QCOMPARE(io.packets.size(), 1);
        QCOMPARE(io.packets[0].length, 725);
        QVERIFY(host.failed());
        QVERIFY(!host.shutdown(false));
        QVERIFY(!host.renderFrame(pattern(13)));
        QVERIFY(!module(host).property("Shutdown").call({false}).isError());
        QVERIFY(!module(host).property("Render").call().isError());
        QCOMPARE(io.packets.size(), 1);
    }

    void randomizedSessionReportAllowlist()
    {
        VirtualTransport io;
        script(io);
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(host.setProperty("updatesPerSecond", 30));
        QVERIFY(host.initialize());
        QRandomGenerator random(0x7d301462);
        for (int frame = 0; frame < 2000; ++frame) {
            if (frame % 7 == 0) {
                QVERIFY(host.setProperty("jrainbow1Leds", int(random.bounded(41))));
                QVERIFY(host.setProperty("jrainbow2Leds", int(random.bounded(41))));
                QVERIFY(host.setProperty("jcorsairLeds", int(random.bounded(121))));
            }
            QList<QRgb> colors;
            for (int led = 0; led < host.metadata().ledNames.size(); ++led) {
                colors.append(qRgb(random.bounded(256), random.bounded(256), random.bounded(256)));
            }
            QVERIFY2(host.renderFrame(colors), qPrintable(host.error()));
        }
        io.featureReplies.enqueue(stateImage(63));
        QVERIFY(host.shutdown(false));
        int outputs = 0;
        int settings = 0;
        int frames = 0;
        for (const auto &packet : io.packets) {
            if (packet.kind == VirtualTransport::Packet::SendFeature) {
                QCOMPARE(packet.length, packet.bytes.size());
                if (packet.bytes.size() == 185) {
                    QCOMPARE(uchar(packet.bytes[0]), 0x52);
                    QCOMPARE(uchar(packet.bytes[184]), 0);
                    ++settings;
                } else {
                    QCOMPARE(packet.bytes.size(), 725);
                    QCOMPARE(packet.bytes.first(5), QByteArray::fromHex("5325060000"));
                    QCOMPARE(packet.bytes.mid(44, 3), QByteArray(3, '\0'));
                    QCOMPARE(packet.bytes.mid(647), QByteArray(78, '\0'));
                    ++frames;
                }
            } else if (packet.kind == VirtualTransport::Packet::Write) {
                QCOMPARE(packet.length, 64);
                QVERIFY(packet.bytes == query(0xb0) || packet.bytes == query(0xb6));
                ++outputs;
            } else if (packet.kind == VirtualTransport::Packet::GetFeature) {
                QCOMPARE(packet.reportId, 0x52);
                QCOMPARE(packet.length, 186);
            } else {
                QCOMPARE(packet.kind, VirtualTransport::Packet::Read);
                QCOMPARE(packet.length, 64);
            }
        }
        QCOMPARE(outputs, 2);
        QCOMPARE(settings, 3);
        QVERIFY(frames > 1900);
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
        VirtualTransport io;
        script(io);
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(host.setProperty("updatesPerSecond", rate));
        QVERIFY(host.initialize());
        io.packets.clear();
        QList<int> sent;
        for (int frame = 0; frame < 300; ++frame) {
            io.packets.clear();
            QVERIFY(host.renderFrame(QList<QRgb>(13, qRgb((frame * 7) % 256, 40, 90))));
            sent.append(io.packets.size());
            if (!io.packets.isEmpty()) {
                QCOMPARE(io.packets.last().bytes,
                    expectedFrame(QList<QRgb>(13, qRgb((frame * 7) % 256, 40, 90)), 0, 0, 0));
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
        VirtualTransport io;
        script(io);
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        for (const QVariant &bad : {QVariant(0), QVariant(31), QVariant(1.5),
                                    QVariant("10"), QVariant(true)}) {
            QVERIFY(!host.setProperty("updatesPerSecond", bad));
        }
        // Keep this test's three-call cadence explicit; the default is now 30.
        QVERIFY(host.setProperty("updatesPerSecond", 10));
        QVERIFY(host.initialize());
        io.packets.clear();
        QVERIFY(host.renderFrame(QList<QRgb>(13, qRgb(10, 20, 30))));
        QCOMPARE(io.packets.size(), 1); // The configured cadence still sends the first frame immediately.
        const QList<QRgb> latest(13, qRgb(80, 90, 100));
        QVERIFY(host.renderFrame(latest));
        QCOMPARE(io.packets.size(), 1);
        QVERIFY(host.setProperty("updatesPerSecond", 30));
        QVERIFY(host.renderFrame(latest));
        QCOMPARE(io.packets.size(), 2);
        QVERIFY(host.setProperty("updatesPerSecond", 1));
        for (int call = 1; call < 30; ++call) {
            QVERIFY(host.renderFrame(QList<QRgb>(13, qRgb(150, 160, 170))));
            QCOMPARE(io.packets.size(), call < 20 ? 2 : 3);
        }
        QVERIFY(host.setProperty("updatesPerSecond", 10));
        QVERIFY(host.renderFrame(latest));
        QCOMPARE(io.packets.size(), 3);
        for (int call = 1; call <= 2; ++call) {
            QVERIFY(host.renderFrame(QList<QRgb>(13, qRgb(170, 180, 190))));
            QCOMPARE(io.packets.size(), call == 2 ? 4 : 3);
        }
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
        VirtualTransport io;
        script(io);
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        // Keep this test's three-call cadence explicit; the default is now 30.
        QVERIFY(host.setProperty("updatesPerSecond", 10));
        QVERIFY(host.initialize());
        io.packets.clear();
        QVERIFY(host.renderFrame(QList<QRgb>(13, qRgb(100, 100, 100))));
        QList<QRgb> target(13, qRgb(100, 100, 100));
        target.last() = qRgb(100, 100, 100 + delta);
        const int due = delta > 2 ? 3 : 15;
        for (int call = 1; call <= due; ++call) {
            QVERIFY(host.renderFrame(target));
            QCOMPARE(io.packets.size(), call < due ? 1 : 2);
        }
        QCOMPARE(io.packets.last().bytes, expectedFrame(target, 0, 0, 0));
    }

    void slowFadeSettlesExactly()
    {
        VirtualTransport io;
        script(io);
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        // Keep this test's three-call cadence explicit; the default is now 30.
        QVERIFY(host.setProperty("updatesPerSecond", 10));
        QVERIFY(host.initialize());
        io.packets.clear();
        QVERIFY(host.renderFrame(QList<QRgb>(13, qRgb(100, 100, 100))));
        for (int call = 0; call < 20; ++call) {
            QVERIFY(host.renderFrame(QList<QRgb>(13, qRgb(101 + call % 2, 100, 100))));
            QCOMPARE(io.packets.size(), 1);
        }
        const QList<QRgb> target(13, qRgb(102, 100, 100));
        // The last alternating frame was already the first sample of this stable target.
        // Stable values settle on the next fractional-cadence pass (call 36 overall).
        for (int call = 2; call <= 17; ++call) {
            QVERIFY(host.renderFrame(target));
            QCOMPARE(io.packets.size(), call < 17 ? 1 : 2);
        }
        QCOMPARE(io.packets.last().bytes, expectedFrame(target, 0, 0, 0));
    }

    void exactBlackAndIndependentKeepalive()
    {
        VirtualTransport io;
        script(io);
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        // Keep this test's three-call cadence explicit; the default is now 30.
        QVERIFY(host.setProperty("updatesPerSecond", 10));
        QVERIFY(host.initialize());
        io.packets.clear();
        QVERIFY(host.renderFrame(QList<QRgb>(13, qRgb(1, 2, 1))));
        const QList<QRgb> black(13, qRgb(0, 0, 0));
        for (int call = 1; call <= 3; ++call) {
            QVERIFY(host.renderFrame(black));
            QCOMPARE(io.packets.size(), call < 3 ? 1 : 2);
        }
        QCOMPARE(io.packets.last().bytes, expectedFrame(black, 0, 0, 0));
        QVERIFY(host.setProperty("updatesPerSecond", 1));
        for (int call = 1; call < 60; ++call) {
            QVERIFY(host.renderFrame(black));
            QCOMPARE(io.packets.size(), 2);
        }
        QVERIFY(host.renderFrame(black));
        QCOMPARE(io.packets.size(), 3);
        QCOMPARE(io.packets.last().bytes, expectedFrame(black, 0, 0, 0));
    }

    void changingFrameBenchmark()
    {
        VirtualTransport io;
        script(io);
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(host.setProperty("jrainbow1Leds", 40));
        QVERIFY(host.setProperty("jrainbow2Leds", 40));
        QVERIFY(host.setProperty("jcorsairLeds", 120));
        // Keep this test's three-call cadence explicit; the default is now 30.
        QVERIFY(host.setProperty("updatesPerSecond", 10));
        QVERIFY(host.initialize());
        auto colors = pattern(213);
        QElapsedTimer timer;
        timer.start();
        for (int frame = 0; frame < 300; ++frame) {
            colors.fill(qRgb((frame * 7) % 256, (frame * 11) % 256, (frame * 13) % 256));
            QVERIFY2(host.renderFrame(colors), qPrintable(host.error()));
        }
        const double milliseconds = timer.nsecsElapsed() / 1000000.0;
        qInfo("MSI 300 changing 213-LED frames: %.3f ms", milliseconds);
        QCOMPARE(io.packets.size(), 107); // Seven initialization operations, then 100 frame reports.
    }

    void featureLengthSemantics()
    {
        VirtualTransport io;
        PluginHost host(&io);
        QVERIFY(host.load(pluginPath()));
        auto *engine = host.findChild<QJSEngine *>();
        for (int size : {185, 725}) {
            QByteArray bytes(size, char(0xa5));
            bytes[0] = char(size == 185 ? 0x52 : 0x53);
            auto array = engine->newArray(uint(size));
            for (int i = 0; i < size; ++i) {
                array.setProperty(uint(i), QJSValue(uchar(bytes[i])));
            }
            QCOMPARE(host.sendFeatureReport(array, size).toInt(), size);
            QCOMPARE(io.packets.last().bytes, bytes);
            io.featureResults.enqueue(size - 1);
            QCOMPARE(host.sendFeatureReport(array, size).toInt(), size - 1);
            for (int received : {size - 1, size}) {
                io.featureReplies.enqueue(bytes.left(received));
                auto reply = host.getFeatureReport(uchar(bytes[0]), size);
                QCOMPARE(reply.property("length").toInt(), received);
                for (int i = 0; i < received; ++i) {
                    QCOMPARE(reply.property(uint(i)).toInt(), uchar(bytes[i]));
                }
            }
        }
    }

    void zonesLifecycleAndHeaders()
    {
        PluginMetadata probed;
        QString error;
        bool accepted = false;
        QVERIFY2(PluginHost::probe(pluginPath(), &probed, &error, endpoint(), &accepted),
                 qPrintable(error));
        QVERIFY(accepted);
        verifyMsiZones(probed, 0, 0, 0);

        VirtualTransport io;
        script(io);
        PluginHost host(&io);
        QVERIFY2(host.load(pluginPath()), qPrintable(host.error()));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        verifyMsiZones(host.metadata(), 0, 0, 0);

        Layout layout;
        ZoneLayout zl;
        zl.split = true;
        const QStringList ids{"onboard", "pipe1", "jrgb1", "jrainbow1", "jrainbow2", "jcorsair"};
        for (int i = 0; i < ids.size(); ++i) {
            zl.placements.insert(ids[i], {0.06 * i, 0.12 * i, 0.25, 0.04, 20.0 * i});
        }
        layout.zones.insert("msi:0", zl);

        const auto verifyPlacementsPreserved = [&] {
            const QJsonArray devices{deviceJson(host.metadata())};
            for (const auto &id : ids) {
                QCOMPARE(layout.zonePlacement("msi:0", id, devices), zl.placements.value(id));
            }
        };

        // Enable JRAINBOW1 and JCORSAIR while leaving JRAINBOW2 empty (skipped row in whole grid).
        QVERIFY(host.setProperty("jrainbow1Leds", 4));
        QVERIFY(host.setProperty("jcorsairLeds", 7));
        QVERIFY2(host.renderFrame(pattern(13)), qPrintable(host.error()));
        verifyMsiZones(host.metadata(), 4, 0, 7);
        verifyPlacementsPreserved();

        // Enable all three headers.
        QVERIFY(host.setProperty("jrainbow2Leds", 10));
        QVERIFY2(host.renderFrame(pattern(24)), qPrintable(host.error()));
        verifyMsiZones(host.metadata(), 4, 10, 7);
        verifyPlacementsPreserved();

        // Disable all three headers back to 0.
        QVERIFY(host.setProperty("jrainbow1Leds", 0));
        QVERIFY(host.setProperty("jrainbow2Leds", 0));
        QVERIFY(host.setProperty("jcorsairLeds", 0));
        QVERIFY2(host.renderFrame(pattern(34)), qPrintable(host.error()));
        verifyMsiZones(host.metadata(), 0, 0, 0);
        verifyPlacementsPreserved();

        // Re-enable to verify placements survive 0 -> non-zero -> 0 -> non-zero.
        QVERIFY(host.setProperty("jrainbow1Leds", 12));
        QVERIFY2(host.renderFrame(pattern(13)), qPrintable(host.error()));
        verifyMsiZones(host.metadata(), 12, 0, 0);
        verifyPlacementsPreserved();
    }

    void zonesSamplingMatchesWholeAndIsolatesMoves()
    {
        VirtualTransport io;
        script(io);
        PluginHost host(&io);
        QVERIFY2(host.load(pluginPath()), qPrintable(host.error()));
        // Enable headers before Initialize with uneven counts and an empty middle header (JRAINBOW2).
        QVERIFY(host.setProperty("jrainbow1Leds", 12));
        QVERIFY(host.setProperty("jrainbow2Leds", 0));
        QVERIFY(host.setProperty("jcorsairLeds", 5));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        verifyMsiZones(host.metadata(), 12, 0, 5);

        const QJsonObject device = deviceJson(host.metadata());
        const QImage canvas = gradientCanvas();
        const Placement whole{0.05, 0.1, 0.7, 0.25, 29.0};

        QMap<QString, Placement> zonePlacements;
        for (const auto &value : device.value("zones").toArray()) {
            const auto zone = value.toObject();
            const Placement zp = Layout::zonePlacementFromWhole(device, zone, whole);
            Placement validated;
            QString error;
            QVERIFY2(Layout::placementFromJson(Layout::json(zp), &validated, &error, true),
                     qPrintable(error));
            zonePlacements.insert(zone.value("id").toString(), zp);

            const auto zoneLeds = zone.value("leds").toArray();
            const auto zonePositions = zone.value("positions").toArray();
            if (!zoneLeds.isEmpty()) {
                const QJsonObject virtualZone{{"size", zone.value("size")}};
                for (qsizetype i = 0; i < zoneLeds.size(); ++i) {
                    const auto wholeLed = device.value("leds").toArray().at(zoneLeds[i].toInt()).toObject();
                    const auto zPos = zonePositions[i].toArray();
                    const QJsonObject zoneLed{{"x", zPos[0]}, {"y", zPos[1]}};
                    const QPointF wholePt = Layout::ledPoint(device, wholeLed, whole);
                    const QPointF zonePt = Layout::ledPoint(virtualZone, zoneLed, zp);
                    QVERIFY(std::abs(wholePt.x() - zonePt.x()) < 1e-9);
                    QVERIFY(std::abs(wholePt.y() - zonePt.y()) < 1e-9);
                }
            }
        }

        const QList<QRgb> wholeSample = Sampler::sample(canvas, device, whole);
        const QList<QRgb> splitSample = Sampler::sampleZones(canvas, device, zonePlacements, whole);
        QCOMPARE(splitSample, wholeSample);

        // Moving jrainbow1 changes only jrainbow1's LEDs.
        QSet<int> movedIndices;
        for (const auto &zone : host.metadata().zones) {
            if (zone.id == "jrainbow1") {
                for (int idx : zone.leds) {
                    movedIndices.insert(idx);
                }
            }
        }
        QCOMPARE(movedIndices.size(), 12);
        zonePlacements["jrainbow1"] = {0.8, 0.82, 0.18, 0.08, 0.0};
        const QList<QRgb> movedSample = Sampler::sampleZones(canvas, device, zonePlacements, whole);
        QCOMPARE(movedSample.size(), wholeSample.size());
        int changedInMoved = 0;
        for (qsizetype i = 0; i < movedSample.size(); ++i) {
            if (movedIndices.contains(int(i))) {
                if (movedSample[i] != wholeSample[i]) {
                    ++changedInMoved;
                }
            } else {
                QCOMPARE(movedSample[i], wholeSample[i]);
            }
        }
        QCOMPARE(changedInMoved, movedIndices.size());
    }
};

int runMsiTests(int argc, char **argv)
{
    MsiTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "msi_tests.moc"
