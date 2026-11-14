#include "pluginhost.h"
#include "virtualtransport.h"
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QtTest>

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
        QVERIFY2(averageMs < 10, qPrintable(QString("Render averaged %1 ms").arg(averageMs)));
    }
};

int runNollieTests(int argc, char **argv)
{
    NollieTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "nollie_tests.moc"
