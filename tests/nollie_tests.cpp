#include "layout.h"
#include "pluginhost.h"
#include "sampler.h"
#include "virtualtransport.h"
#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QtTest>
#include <cmath>

namespace {
QString pluginPath()
{
    return QFINDTESTDATA("../plugins/nollie8.js");
}

QByteArray report(const QByteArray &payload)
{
    QByteArray bytes(1, '\0');
    bytes += payload;
    bytes.resize(65, '\0');
    return bytes;
}

QByteArray countReply(const QList<int> &counts)
{
    QByteArray reply;
    for (int count : counts) {
        reply.append(char(count & 255));
        reply.append(char(count >> 8));
    }
    return reply;
}

void script(VirtualTransport &transport, const QList<int> &counts)
{
    transport.replies.enqueue(QByteArray::fromHex("fc0107"));
    transport.replies.enqueue(countReply(counts));
}

QJsonObject deviceJson(const PluginMetadata &metadata, const QString &id = QStringLiteral("nollie:0"))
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

void verifyZonesMatchCounts(const PluginMetadata &metadata, const QList<int> &expectedCounts)
{
    QCOMPARE(metadata.zones.size(), 8);
    QVector<int> coverage(metadata.ledNames.size(), 0);
    int offset = 0;
    for (int c = 0; c < 8; ++c) {
        const auto &zone = metadata.zones[c];
        QCOMPARE(zone.id, QString("ch%1").arg(c + 1));
        QCOMPARE(zone.name, QString("Channel %1").arg(c + 1));
        QCOMPARE(zone.size, QSize(qMax(1, expectedCounts[c]), 1));
        QCOMPARE(zone.leds.size(), expectedCounts[c]);
        QCOMPARE(zone.positions.size(), expectedCounts[c]);
        for (int i = 0; i < expectedCounts[c]; ++i) {
            const int ledIndex = zone.leds[i];
            QCOMPARE(ledIndex, offset + i);
            QCOMPARE(zone.positions[i], QPoint(i, 0));
            QCOMPARE(metadata.ledPositions[ledIndex], QPoint(i, c));
            ++coverage[ledIndex];
        }
        offset += expectedCounts[c];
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
}

class NollieTests : public QObject
{
    Q_OBJECT
private slots:
    void metadataAndValidate()
    {
        PluginMetadata metadata;
        QString error;
        bool accepted = false;
        QVERIFY2(PluginHost::probe(pluginPath(), &metadata, &error, {{"interface", 0}}, &accepted),
                 qPrintable(error));
        QVERIFY(accepted);
        QCOMPARE(metadata.name, QString("Nollie 8 v2"));
        QCOMPARE(metadata.publisher, QString("Omaneon"));
        QCOMPARE(metadata.type, QString("hid"));
        QCOMPARE(metadata.vendorId, 0x16d2);
        QCOMPARE(metadata.productId, 0x1f01);
        QCOMPARE(metadata.size, QSize(21, 8));
        QCOMPARE(metadata.ledNames.size(), 168);
        QCOMPARE(metadata.parameters.size(), 9);
        for (int c = 0; c < 8; ++c) {
            const auto spec = metadata.parameters[c];
            QCOMPARE(spec.value("property").toString(), QString("channel%1Leds").arg(c + 1));
            QCOMPARE(spec.value("label").toString(), QString("Channel %1 LEDs").arg(c + 1));
            QCOMPARE(spec.value("type").toString(), QString("number"));
            QCOMPARE(spec.value("default").toInt(), -1);
            QCOMPARE(spec.value("min").toInt(), -1);
            QCOMPARE(spec.value("max").toInt(), 126);
            QCOMPARE(spec.value("step").toInt(), 1);
        }
        const auto idle = metadata.parameters.last();
        QCOMPARE(idle.value("property").toString(), QString("idleColor"));
        QCOMPARE(idle.value("label").toString(), QString("Idle color"));
        QCOMPARE(idle.value("type").toString(), QString("color"));
        QCOMPARE(idle.value("default").toString(), QString("#000000"));
        QVERIFY(PluginHost::probe(pluginPath(), &metadata, &error, {{"interface", 1}}, &accepted));
        QVERIFY(!accepted);
        QVERIFY(PluginHost::probe(pluginPath(), &metadata, &error, {}, &accepted));
        QVERIFY(!accepted);
    }

    void initializeAndAutomaticLayout()
    {
        VirtualTransport transport;
        const QList<int> counts{30, 0, 126, 1, 2, 3, 4, 5};
        script(transport, counts);
        PluginHost host(&transport);
        QSignalSpy messages(&host, &PluginHost::messageLogged);
        QVERIFY2(host.load(pluginPath()), qPrintable(host.error()));
        QVERIFY(host.setProperty("idleColor", "#123aBc"));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QCOMPARE(transport.packets.size(), 5);
        for (int i = 0; i < 5; ++i) {
            const auto &packet = transport.packets[i];
            if (i == 1 || i == 3) {
                QCOMPARE(packet.kind, VirtualTransport::Packet::Read);
                QCOMPARE(packet.length, 64);
                QCOMPARE(packet.timeoutMs, 100);
            } else {
                QCOMPARE(packet.kind, VirtualTransport::Packet::Write);
                QCOMPARE(packet.length, 65);
            }
        }
        QCOMPARE(transport.packets[0].bytes, report(QByteArray::fromHex("fc01")));
        QCOMPARE(transport.packets[2].bytes, report(QByteArray::fromHex("fc03")));
        QCOMPARE(transport.packets[4].bytes, report(QByteArray::fromHex("fe0200123abc640a0001")));
        QCOMPARE(messages.size(), 1);
        QVERIFY(messages.first().first().toString().contains("7"));
        QCOMPARE(host.metadata().size, QSize(126, 8));
        int index = 0;
        for (int c = 0; c < 8; ++c) {
            for (int i = 0; i < counts[c]; ++i) {
                QCOMPARE(host.metadata().ledNames[index], QString("Ch%1 LED %2").arg(c + 1).arg(i + 1));
                QCOMPARE(host.metadata().ledPositions[index], QPoint(i, c));
                ++index;
            }
        }
        QCOMPARE(host.metadata().ledNames.size(), index);
    }

    void fallback_data()
    {
        QTest::addColumn<QByteArray>("reply");
        QTest::newRow("timeout") << QByteArray();
        QTest::newRow("truncated") << countReply({30, 0, 126});
        QTest::newRow("above maximum") << countReply({30, 0, 126, 127, 1, 2, 3, 4});
        QTest::newRow("count above 126") << countReply({30, 0, 126, 256, 1, 2, 3, 4});
    }

    void fallback()
    {
        QFETCH(QByteArray, reply);
        VirtualTransport transport;
        transport.replies.enqueue({});
        transport.replies.enqueue(reply);
        PluginHost host(&transport);
        QSignalSpy messages(&host, &PluginHost::messageLogged);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(host.setProperty("channel2Leds", 4));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QCOMPARE(messages.size(), 0);
        QCOMPARE(host.metadata().size, QSize(21, 8));
        QCOMPARE(host.metadata().ledNames.size(), 7 * 21 + 4);
        QCOMPARE(transport.packets.size(), 5);
        QCOMPARE(transport.packets.last().bytes, report(QByteArray::fromHex("fe0200000000640a0001")));
    }

    void overridesAndLayoutUpdates()
    {
        VirtualTransport transport;
        script(transport, {30, 0, 126, 1, 2, 3, 4, 5});
        PluginHost host(&transport);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(!host.setProperty("channel1Leds", -2));
        QVERIFY(!host.setProperty("channel1Leds", 127));
        QVERIFY(!host.setProperty("channel1Leds", 1.5));
        QVERIFY(!host.setProperty("idleColor", "red"));
        QVERIFY(host.setProperty("channel1Leds", 2));
        QVERIFY(host.initialize());
        QCOMPARE(host.metadata().ledNames.size(), 143);
        QCOMPARE(host.metadata().ledPositions[2], QPoint(0, 2));
        QVERIFY(host.setProperty("channel3Leds", 0));
        QVERIFY(host.renderFrame(QList<QRgb>(143, qRgb(1, 2, 3))));
        QCOMPARE(host.metadata().size, QSize(5, 8));
        QCOMPARE(host.metadata().ledNames.size(), 17);
        QVERIFY(host.setProperty("channel1Leds", -1));
        QVERIFY(host.renderFrame(QList<QRgb>(17, qRgb(1, 2, 3))));
        QCOMPARE(host.metadata().size, QSize(30, 8));
        QCOMPARE(host.metadata().ledNames.size(), 45);
        for (int c = 1; c <= 8; ++c) {
            QVERIFY(host.setProperty(QString("channel%1Leds").arg(c), 0));
        }
        QVERIFY(host.renderFrame(QList<QRgb>(45, qRgb(1, 2, 3))));
        QCOMPARE(host.metadata().size, QSize(1, 8));
        QVERIFY(host.metadata().ledNames.isEmpty());
        QVERIFY(host.renderFrame({}));
    }

    void exactFrame()
    {
        VirtualTransport transport;
        const QList<int> counts{30, 0, 126, 1, 2, 3, 4, 5};
        script(transport, counts);
        PluginHost host(&transport);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(host.initialize());
        QList<QRgb> colors;
        for (int i = 0; i < host.metadata().ledNames.size(); ++i) {
            colors.append(qRgb((i * 3 + 1) % 256, (i * 5 + 2) % 256, (i * 7 + 3) % 256));
        }
        transport.packets.clear();
        QVERIFY2(host.renderFrame(colors), qPrintable(host.error()));
        QCOMPARE(transport.packets.size(), 49);
        int offset = 0;
        for (int c = 0; c < 8; ++c) {
            for (int p = 0; p < 6; ++p) {
                const int id = c * 6 + p;
                QByteArray expected(65, '\0');
                expected[1] = char(id);
                for (int slot = 0; slot < 21; ++slot) {
                    const int led = p * 21 + slot;
                    if (led < counts[c]) {
                        const QRgb rgb = colors[offset + led];
                        expected[2 + slot * 3] = char(qGreen(rgb));
                        expected[3 + slot * 3] = char(qRed(rgb));
                        expected[4 + slot * 3] = char(qBlue(rgb));
                    }
                }
                QCOMPARE(transport.packets[id].kind, VirtualTransport::Packet::Write);
                QCOMPARE(transport.packets[id].bytes, expected);
            }
            offset += counts[c];
        }
        // Boundary LED 21 must start the second packet, rather than spill into padding.
        QCOMPARE(uchar(transport.packets[1].bytes[2]), qGreen(colors[21]));
        QCOMPARE(uchar(transport.packets[1].bytes[3]), qRed(colors[21]));
        QCOMPARE(uchar(transport.packets[1].bytes[4]), qBlue(colors[21]));
        QCOMPARE(transport.packets.last().kind, VirtualTransport::Packet::Write);
        QCOMPARE(transport.packets.last().bytes, report(QByteArray::fromHex("ff")));
        transport.packets.clear();
        QVERIFY(host.renderFrame(QList<QRgb>(colors.size(), qRgb(0, 0, 0))));
        // Reused buffers must not retain any color from the previous frame.
        for (int id = 0; id < 48; ++id) {
            QByteArray expected(65, '\0');
            expected[1] = char(id);
            QCOMPARE(transport.packets[id].bytes, expected);
        }
    }

    void shutdown_data()
    {
        QTest::addColumn<bool>("suspending");
        QTest::newRow("normal") << false;
        QTest::newRow("suspend") << true;
    }

    void shutdown()
    {
        QFETCH(bool, suspending);
        VirtualTransport transport;
        PluginHost host(&transport);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(host.initialize());
        QVERIFY(host.setProperty("idleColor", "#987654"));
        transport.packets.clear();
        QVERIFY(host.shutdown(suspending));
        QCOMPARE(transport.packets.size(), 2);
        QCOMPARE(transport.packets[0].kind, VirtualTransport::Packet::Write);
        QCOMPARE(transport.packets[1].kind, VirtualTransport::Packet::Write);
        QCOMPARE(transport.packets[0].bytes, report(QByteArray::fromHex("fe0200987654640a0001")));
        QCOMPARE(transport.packets[1].bytes, report(QByteArray::fromHex("fe0100")));
    }

    void fullFrameTiming()
    {
        VirtualTransport transport;
        script(transport, QList<int>(8, 126));
        PluginHost host(&transport);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(host.initialize());
        QCOMPARE(host.metadata().ledNames.size(), 1008);
        const QList<QRgb> colors(1008, qRgb(17, 83, 229));
        qint64 totalNs = 0;
        for (int frame = 0; frame < 100; ++frame) {
            transport.packets.clear();
            QElapsedTimer timer;
            timer.start();
            const bool rendered = host.renderFrame(colors);
            totalNs += timer.nsecsElapsed();
            QVERIFY2(rendered, qPrintable(host.error()));
            QCOMPARE(transport.packets.size(), 49);
        }
        const double averageMs = double(totalNs) / 100 / 1000000;
        qInfo("Nollie Render: %.3f ms/frame over 100 full frames", averageMs);
    }

    void zonesLifecycleAndStability()
    {
        PluginMetadata probed;
        QString error;
        bool accepted = false;
        QVERIFY2(PluginHost::probe(pluginPath(), &probed, &error, {{"interface", 0}}, &accepted),
                 qPrintable(error));
        QVERIFY(accepted);
        verifyZonesMatchCounts(probed, QList<int>(8, 21));

        VirtualTransport transport;
        const QList<int> automatic{30, 0, 12, 1, 2, 3, 4, 5};
        script(transport, automatic);
        PluginHost host(&transport);
        QVERIFY2(host.load(pluginPath()), qPrintable(host.error()));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        verifyZonesMatchCounts(host.metadata(), automatic);

        // Save a distinct placement for every zone (including the initially empty ch2),
        // then change channel counts to 0 and back and verify placements stay intact.
        Layout layout;
        ZoneLayout zl;
        zl.split = true;
        for (int c = 0; c < 8; ++c) {
            zl.placements.insert(QString("ch%1").arg(c + 1),
                                 {0.05 * c, 0.1 * c, 0.2, 0.015, 15.0 * c});
        }
        layout.zones.insert("nollie:0", zl);

        // Uneven overrides including zeroing an active channel and populating an empty one.
        QVERIFY(host.setProperty("channel1Leds", 5));
        QVERIFY(host.setProperty("channel2Leds", 7));
        QVERIFY(host.setProperty("channel3Leds", 0));
        QVERIFY2(host.renderFrame(QList<QRgb>(host.metadata().ledNames.size(), qRgb(0, 0, 0))),
                 qPrintable(host.error()));
        verifyZonesMatchCounts(host.metadata(), {5, 7, 0, 1, 2, 3, 4, 5});

        const auto verifyPlacementsPreserved = [&] {
            const QJsonArray devices{deviceJson(host.metadata())};
            for (int c = 0; c < 8; ++c) {
                const QString id = QString("ch%1").arg(c + 1);
                QCOMPARE(layout.zonePlacement("nollie:0", id, devices), zl.placements.value(id));
            }
        };
        verifyPlacementsPreserved();

        // Zero all 8 channels; every zone stays declared and keeps its placement.
        for (int c = 1; c <= 8; ++c) {
            QVERIFY(host.setProperty(QString("channel%1Leds").arg(c), 0));
        }
        QVERIFY2(host.renderFrame(QList<QRgb>(host.metadata().ledNames.size(), qRgb(0, 0, 0))),
                 qPrintable(host.error()));
        verifyZonesMatchCounts(host.metadata(), QList<int>(8, 0));
        verifyPlacementsPreserved();

        // Restore channel 1 to a new count and channel 3 to automatic (-1).
        QVERIFY(host.setProperty("channel1Leds", 9));
        QVERIFY(host.setProperty("channel3Leds", -1));
        QVERIFY2(host.renderFrame({}), qPrintable(host.error()));
        verifyZonesMatchCounts(host.metadata(), {9, 0, 12, 0, 0, 0, 0, 0});
        verifyPlacementsPreserved();
    }

    void zonesSamplingMatchesWholeAndIsolatesMoves()
    {
        VirtualTransport transport;
        const QList<int> counts{24, 0, 6, 1, 15, 3, 0, 8};
        script(transport, counts);
        PluginHost host(&transport);
        QVERIFY2(host.load(pluginPath()), qPrintable(host.error()));
        QVERIFY2(host.initialize(), qPrintable(host.error()));

        const QJsonObject device = deviceJson(host.metadata());
        const QImage canvas = gradientCanvas();
        // Rotated, edge-hanging, small height (< 0.16 so per-channel height is < 0.02).
        const Placement whole{-0.15, 0.12, 0.75, 0.12, 37.0};

        QMap<QString, Placement> zonePlacements;
        for (const auto &value : device.value("zones").toArray()) {
            const auto zone = value.toObject();
            const Placement zp = Layout::zonePlacementFromWhole(device, zone, whole);
            Placement validated;
            QString error;
            QVERIFY2(Layout::placementFromJson(Layout::json(zp), &validated, &error, true),
                     qPrintable(error));
            zonePlacements.insert(zone.value("id").toString(), zp);

            // Verify the zone placement itself maps every LED to the exact same canvas point.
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

        // Moving ch3 changes only ch3's LEDs.
        QSet<int> movedIndices;
        for (const auto &zone : host.metadata().zones) {
            if (zone.id == "ch3") {
                for (int idx : zone.leds) {
                    movedIndices.insert(idx);
                }
            }
        }
        QCOMPARE(movedIndices.size(), 6);
        zonePlacements["ch3"] = {0.82, 0.85, 0.15, 0.05, 0.0};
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

int runNollieTests(int argc, char **argv)
{
    NollieTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "nollie_tests.moc"
