#include "cli.h"
#include "daemon.h"
#include "layout.h"
#include "sampler.h"
#include "shape.h"
#include "virtualenumerator.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QUuid>
#include <QtMath>
#include <QtTest>
#include <cmath>

namespace {
constexpr const char *SingleZonePlugin = R"JS(
// Source: original test fixture for Omaneon.
export function Name() { return "Virtual Single"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [4, 1]; }
let count = 4;
export function LedNames() { return ["LED 1", "LED 2", "LED 3", "LED 4"]; }
export function LedPositions() { return [[0, 0], [1, 0], [2, 0], [3, 0]]; }
export function ControllableParameters() {
    return [
        {property: "ledCount", label: "LED count", type: "number", default: 4, min: 0, max: 16, step: 1}
    ];
}
function updateLayout() {
    if (count === ledCount) {
        return;
    }
    device.setLeds([], []);
    device.setSize([Math.max(1, ledCount), 1]);
    const names = [];
    const positions = [];
    for (let i = 0; i < ledCount; ++i) {
        names.push("LED " + (i + 1));
        positions.push([i, 0]);
    }
    count = ledCount;
    device.setLeds(names, positions);
}
export function Initialize() { updateLayout(); }
export function Render() {
    updateLayout();
    const rgb = device.colors();
    const packet = [0xb5].concat(rgb);
    device.write(packet, packet.length);
}
export function Shutdown() {}
)JS";

QImage quadrantCanvas()
{
    QImage image(320, 200, QImage::Format_RGB32);
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const bool right = x >= 160;
            const bool bottom = y >= 100;
            if (!right && !bottom) {
                image.setPixel(x, y, qRgb(240, 0, 0));     // top-left: red
            } else if (right && !bottom) {
                image.setPixel(x, y, qRgb(0, 240, 0));     // top-right: green
            } else if (right && bottom) {
                image.setPixel(x, y, qRgb(0, 0, 240));     // bottom-right: blue
            } else {
                image.setPixel(x, y, qRgb(240, 240, 0));   // bottom-left: yellow
            }
        }
    }
    return image;
}

QImage crossCanvas()
{
    // Distinct colors at 12 o'clock (red), 3 o'clock (green), 6 o'clock (blue), 9 o'clock (yellow)
    // around canvas center (160, 100).
    QImage image(320, 200, QImage::Format_RGB32);
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const double dx = x + 0.5 - 160.0;
            const double dy = y + 0.5 - 100.0;
            if (std::abs(dy) >= std::abs(dx)) {
                image.setPixel(x, y, dy < 0 ? qRgb(240, 0, 0) : qRgb(0, 0, 240));
            } else {
                image.setPixel(x, y, dx > 0 ? qRgb(0, 240, 0) : qRgb(240, 240, 0));
            }
        }
    }
    return image;
}

QJsonObject makeStripDevice(const QString &id, int count)
{
    QJsonArray leds;
    for (int i = 0; i < count; ++i) {
        leds.append(QJsonObject{{"name", QString("LED %1").arg(i + 1)}, {"x", i}, {"y", 0}});
    }
    return {{"id", id}, {"size", QJsonArray{qMax(1, count), 1}}, {"leds", leds}};
}

QJsonObject makeZonedDevice(const QString &id, int leftCount, int rightCount)
{
    const int total = leftCount + rightCount;
    QJsonArray leds, leftLeds, leftPos, rightLeds, rightPos;
    for (int i = 0; i < leftCount; ++i) {
        leds.append(QJsonObject{{"name", QString("L%1").arg(i)}, {"x", i}, {"y", 0}});
        leftLeds.append(i);
        leftPos.append(QJsonArray{i, 0});
    }
    for (int i = 0; i < rightCount; ++i) {
        leds.append(QJsonObject{{"name", QString("R%1").arg(i)}, {"x", leftCount + i}, {"y", 0}});
        rightLeds.append(leftCount + i);
        rightPos.append(QJsonArray{i, 0});
    }
    return {
        {"id", id},
        {"size", QJsonArray{qMax(1, total), 1}},
        {"leds", leds},
        {"zones", QJsonArray{
            QJsonObject{{"id", "left"}, {"name", "Left"}, {"size", QJsonArray{qMax(1, leftCount), 1}},
                        {"leds", leftLeds}, {"positions", leftPos}},
            QJsonObject{{"id", "right"}, {"name", "Right"}, {"size", QJsonArray{qMax(1, rightCount), 1}},
                        {"leds", rightLeds}, {"positions", rightPos}}
        }}
    };
}
}

class ShapeTests : public QObject
{
    Q_OBJECT
    QTemporaryDir root;
    QString config;
    QByteArray previousConfig, previousTheme;
    VirtualEnumerator devices;
    std::unique_ptr<Daemon> daemon;
    QLocalSocket socket;

    static QByteArray read(const QString &fileName)
    {
        QFile file(fileName);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    static void write(const QString &fileName, const QByteArray &data)
    {
        QFile file(fileName);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(data), data.size());
    }

    void start(const QStringList &pluginDirs)
    {
        daemon = std::make_unique<Daemon>(root.filePath("omaneon/daemon.sock"), &devices, pluginDirs);
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        socket.connectToServer(root.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"].toInt(),
                     devices.endpoints().size());
    }

    void stop()
    {
        socket.abort();
        daemon.reset();
    }

    QJsonObject call(const QString &method, const QJsonObject &params = {}, const QString &code = {})
    {
        socket.write(QJsonDocument(QJsonObject{{"method", method}, {"params", params}})
                     .toJson(QJsonDocument::Compact) + '\n');
        QElapsedTimer timer;
        timer.start();
        while (!socket.canReadLine() && timer.elapsed() < 3000) {
            QTest::qWait(1);
        }
        const auto reply = QJsonDocument::fromJson(socket.readLine()).object();
        if (reply.isEmpty() || reply["error"].toObject()["code"].toString() != code) {
            QTest::qFail(qPrintable(method + " " + QJsonDocument(reply).toJson()), __FILE__, __LINE__);
        }
        return reply["result"].toObject();
    }

    void addVirtual(int index)
    {
        DeviceEndpoint endpoint;
        endpoint.bus = "virtual";
        endpoint.path = QString::number(index);
        devices.addEndpoint(endpoint);
    }

private slots:
    void initTestCase()
    {
        QVERIFY(root.isValid());
        QVERIFY(QDir().mkpath(root.filePath("zoned")));
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"),
                            root.filePath("zoned/virtual.js")));
        // Some plugins omit a zone altogether when its LED count reaches zero.
        QVERIFY(QDir().mkpath(root.filePath("changing")));
        auto changing = read(root.filePath("zoned/virtual.js"));
        changing.replace("return zones;", "return zones.filter(zone => zone.leds.length > 0);");
        write(root.filePath("changing/virtual.js"), changing);
        QVERIFY(QDir().mkpath(root.filePath("unzoned")));
        write(root.filePath("unzoned/single.js"), SingleZonePlugin);
    }

    void init()
    {
        previousConfig = qgetenv("OMANEON_CONFIG_DIR");
        previousTheme = qgetenv("OMANEON_THEME_DIR");
        config = root.filePath(QUuid::createUuid().toString(QUuid::Id128));
        QVERIFY(QDir().mkpath(config));
        qputenv("OMANEON_CONFIG_DIR", config.toUtf8());
        qputenv("OMANEON_THEME_DIR", config.toUtf8());
    }

    void cleanup()
    {
        stop();
        for (const auto &endpoint : devices.endpoints()) {
            devices.removeEndpoint(endpoint.id());
        }
        if (previousConfig.isNull()) {
            qunsetenv("OMANEON_CONFIG_DIR");
        } else {
            qputenv("OMANEON_CONFIG_DIR", previousConfig);
        }
        if (previousTheme.isNull()) {
            qunsetenv("OMANEON_THEME_DIR");
        } else {
            qputenv("OMANEON_THEME_DIR", previousTheme);
        }
    }

    void shapeParsingAndValidation()
    {
        Shape parsed;
        QString error;
        QVERIFY(Shape::fromJson(QJsonObject{{"type", "line"}}, &parsed, &error));
        QCOMPARE(parsed.kind, Shape::Kind::Line);
        QVERIFY(parsed.isDefault());
        QCOMPARE(parsed.toJson(), QJsonObject({{"type", "line"}}));

        QVERIFY(Shape::fromJson(QJsonObject{{"type", "ring"}}, &parsed, &error));
        QCOMPARE(parsed.kind, Shape::Kind::Ring);
        QCOMPARE(parsed.reverse, false);
        QCOMPARE(parsed.toJson(), QJsonObject({{"type", "ring"}, {"reverse", false}}));

        QVERIFY(Shape::fromJson(QJsonObject{{"type", "ring"}, {"reverse", true}}, &parsed, &error));
        QCOMPARE(parsed.reverse, true);
        QCOMPARE(Shape::describe(parsed), QString("ring (reverse)"));

        QVERIFY(Shape::fromJson(QJsonObject{{"type", "frame"}, {"reverse", true}}, &parsed, &error));
        QCOMPARE(parsed.kind, Shape::Kind::Frame);
        QCOMPARE(parsed.reverse, true);

        QVERIFY(Shape::fromJson(QJsonObject{{"type", "matrix"}, {"columns", 4}}, &parsed, &error));
        QCOMPARE(parsed.kind, Shape::Kind::Matrix);
        QCOMPARE(parsed.columns, 4);
        QCOMPARE(parsed.zigzag, false);
        QCOMPARE(parsed.reverse, false);
        QCOMPARE(Shape::describe(parsed), QString("matrix (columns=4)"));

        QVERIFY(Shape::fromJson(QJsonObject{{"type", "matrix"}, {"columns", 8},
                                            {"zigzag", true}, {"reverse", true}}, &parsed, &error));
        QCOMPARE(Shape::describe(parsed), QString("matrix (columns=8, zigzag, reverse)"));

        const QList<QJsonValue> invalid{
            QJsonValue::Null,
            QJsonValue(42),
            QJsonValue("ring"),
            QJsonObject{},
            QJsonObject{{"type", "circle"}},
            QJsonObject{{"type", "line"}, {"reverse", false}},
            QJsonObject{{"type", "line"}, {"columns", 2}},
            QJsonObject{{"type", "ring"}, {"reverse", "yes"}},
            QJsonObject{{"type", "ring"}, {"columns", 4}},
            QJsonObject{{"type", "ring"}, {"zigzag", true}},
            QJsonObject{{"type", "frame"}, {"zigzag", false}},
            QJsonObject{{"type", "frame"}, {"extra", 1}},
            QJsonObject{{"type", "matrix"}},
            QJsonObject{{"type", "matrix"}, {"columns", 0}},
            QJsonObject{{"type", "matrix"}, {"columns", -2}},
            QJsonObject{{"type", "matrix"}, {"columns", 2.5}},
            QJsonObject{{"type", "matrix"}, {"columns", Shape::MaxColumns + 1}},
            QJsonObject{{"type", "matrix"}, {"columns", 4}, {"zigzag", 1}},
            QJsonObject{{"type", "matrix"}, {"columns", 4}, {"reverse", "no"}},
            QJsonObject{{"type", "matrix"}, {"columns", 4}, {"extra", true}}
        };
        for (const auto &bad : invalid) {
            error.clear();
            QVERIFY2(!Shape::fromJson(bad, &parsed, &error),
                     qPrintable(QJsonDocument(QJsonArray{bad}).toJson(QJsonDocument::Compact)));
            QVERIFY(!error.isEmpty());
        }
    }

    void shapeGeometryPositionsAndFootprints()
    {
        // Round placement on 320x200: 80x80 pixels centered at (0.5, 0.5).
        const Placement roundBox{0.375, 0.3, 0.25, 0.4, 0};

        // 0 and 1 LED edge cases across every shape.
        for (const auto kind : {Shape::Kind::Line, Shape::Kind::Ring,
                                Shape::Kind::Frame, Shape::Kind::Matrix}) {
            Shape s;
            s.kind = kind;
            s.columns = 4;
            QVERIFY(Shape::samples(s, 0, roundBox).isEmpty());
            const auto one = Shape::samples(s, 1, roundBox);
            QCOMPARE(one.size(), 1);
            QVERIFY(std::abs(one[0].center.x() - 0.5) < 1e-9);
            QVERIFY(std::abs(one[0].center.y() - 0.5) < 1e-9);
            QVERIFY(std::abs(one[0].u.x() - roundBox.width * 0.5) < 1e-9);
            QVERIFY(std::abs(one[0].v.y() - roundBox.height * 0.5) < 1e-9);
        }

        // Ring: 4 LEDs clockwise from 12 o'clock on an 80x80 px box.
        {
            Shape ring;
            ring.kind = Shape::Kind::Ring;
            const auto pts = Shape::samples(ring, 4, roundBox);
            QCOMPARE(pts.size(), 4);
            // Top (0), right (1), bottom (2), left (3).
            QVERIFY(std::abs(pts[0].center.x() - 0.5) < 1e-9 && pts[0].center.y() < 0.5);
            QVERIFY(pts[1].center.x() > 0.5 && std::abs(pts[1].center.y() - 0.5) < 1e-9);
            QVERIFY(std::abs(pts[2].center.x() - 0.5) < 1e-9 && pts[2].center.y() > 0.5);
            QVERIFY(pts[3].center.x() < 0.5 && std::abs(pts[3].center.y() - 0.5) < 1e-9);
            // Distance between neighbors in canvas pixels matches footprint size.
            const double dxPx = (pts[1].center.x() - pts[0].center.x()) * 320.0;
            const double dyPx = (pts[1].center.y() - pts[0].center.y()) * 200.0;
            const double neighborDistPx = std::hypot(dxPx, dyPx);
            const double footWidthPx = 2.0 * std::hypot(pts[0].u.x() * 320.0, pts[0].u.y() * 200.0);
            const double footHeightPx = 2.0 * std::hypot(pts[0].v.x() * 320.0, pts[0].v.y() * 200.0);
            QVERIFY(std::abs(footWidthPx - neighborDistPx) < 1e-6);
            QVERIFY(std::abs(footHeightPx - neighborDistPx) < 1e-6);

            // Reversed ring keeps LED 0 at 12 o'clock and moves LED 1 to 9 o'clock.
            ring.reverse = true;
            const auto rev = Shape::samples(ring, 4, roundBox);
            QCOMPARE(rev[0].center, pts[0].center);
            QCOMPARE(rev[1].center, pts[3].center);
            QCOMPARE(rev[2].center, pts[2].center);
            QCOMPARE(rev[3].center, pts[1].center);

            // Rotation moves LED 0 clockwise from 12 o'clock to 3 o'clock at 90 degrees.
            ring.reverse = false;
            Placement rotated = roundBox;
            rotated.rotation = 90;
            const auto rotPts = Shape::samples(ring, 4, rotated);
            QVERIFY(rotPts[0].center.x() > 0.5 && std::abs(rotPts[0].center.y() - 0.5) < 1e-9);
            // A round ring stays round on the non-square canvas at any rotation.
            for (const double degrees : {0.0, 30.0, 45.0, 90.0, 200.0}) {
                rotated.rotation = degrees;
                const auto points = Shape::samples(ring, 12, rotated);
                const auto radius = [](const ShapeSample &s) {
                    return std::hypot((s.center.x() - 0.5) * 320.0, (s.center.y() - 0.5) * 200.0);
                };
                for (const auto &point : points) {
                    QVERIFY(std::abs(radius(point) - radius(points[0])) < 1e-6);
                    QVERIFY(std::abs(point.u.x() * 320.0 - point.v.y() * 200.0) < 1e-6);
                }
            }
        }

        // Frame on full 320x200 canvas with 22 LEDs: exact 40x40 px spacing and footprints.
        {
            Shape frame;
            frame.kind = Shape::Kind::Frame;
            const Placement full{0, 0, 1, 1, 0};
            const auto pts = Shape::samples(frame, 22, full, {320, 200});
            QCOMPARE(pts.size(), 22);
            // LED 0 at (20, 20) px -> (20/320, 20/200).
            QVERIFY(std::abs(pts[0].center.x() * 320.0 - 20.0) < 1e-6);
            QVERIFY(std::abs(pts[0].center.y() * 200.0 - 20.0) < 1e-6);
            // LED 7 at top-right corner (300, 20) px.
            QVERIFY(std::abs(pts[7].center.x() * 320.0 - 300.0) < 1e-6);
            QVERIFY(std::abs(pts[7].center.y() * 200.0 - 20.0) < 1e-6);
            // LED 11 at bottom-right corner (300, 180) px.
            QVERIFY(std::abs(pts[11].center.x() * 320.0 - 300.0) < 1e-6);
            QVERIFY(std::abs(pts[11].center.y() * 200.0 - 180.0) < 1e-6);
            // Every consecutive pair around the outline is 40 px apart, matching footprint.
            for (int i = 0; i < 22; ++i) {
                const auto &a = pts[i];
                const auto &b = pts[(i + 1) % 22];
                const double distPx = std::hypot((b.center.x() - a.center.x()) * 320.0,
                                                 (b.center.y() - a.center.y()) * 200.0);
                QVERIFY2(std::abs(distPx - 40.0) < 1e-6, qPrintable(QString::number(distPx)));
                QVERIFY(std::abs(2.0 * a.u.x() * 320.0 - 40.0) < 1e-6);
                QVERIFY(std::abs(2.0 * a.v.y() * 200.0 - 40.0) < 1e-6);
            }
            // Reversed 4-LED frame on 100x100 px box goes TL -> BL -> BR -> TR.
            const auto four = Shape::samples(frame, 4, roundBox);
            frame.reverse = true;
            const auto fourRev = Shape::samples(frame, 4, roundBox);
            QCOMPARE(fourRev[0].center, four[0].center);
            QCOMPARE(fourRev[1].center, four[3].center);
            QCOMPARE(fourRev[2].center, four[2].center);
            QCOMPARE(fourRev[3].center, four[1].center);
        }

        // Matrix: raster, zigzag, reverse, zigzag+reverse, partial row, fewer LEDs than columns.
        {
            Shape matrix;
            matrix.kind = Shape::Kind::Matrix;
            matrix.columns = 3;
            const Placement full{0, 0, 1, 1, 0};
            const auto normal = Shape::samples(matrix, 6, full);
            QCOMPARE(normal.size(), 6);
            // Row 0: cols 0, 1, 2 at y = 0.25; Row 1: cols 0, 1, 2 at y = 0.75.
            QVERIFY(std::abs(normal[0].center.x() - 1.0 / 6.0) < 1e-9);
            QVERIFY(std::abs(normal[0].center.y() - 0.25) < 1e-9);
            QVERIFY(std::abs(normal[3].center.x() - 1.0 / 6.0) < 1e-9);
            QVERIFY(std::abs(normal[3].center.y() - 0.75) < 1e-9);
            QVERIFY(std::abs(normal[5].center.x() - 5.0 / 6.0) < 1e-9);
            QVERIFY(std::abs(normal[5].center.y() - 0.75) < 1e-9);

            matrix.zigzag = true;
            const auto zz = Shape::samples(matrix, 6, full);
            QCOMPARE(zz[0].center, normal[0].center);
            QCOMPARE(zz[2].center, normal[2].center);
            QCOMPARE(zz[3].center, normal[5].center); // Row 1 reversed.
            QCOMPARE(zz[4].center, normal[4].center);
            QCOMPARE(zz[5].center, normal[3].center);

            matrix.reverse = true;
            const auto zzRev = Shape::samples(matrix, 6, full);
            for (int i = 0; i < 6; ++i) {
                QCOMPARE(zzRev[i].center, zz[5 - i].center);
            }

            // Partial last row with zigzag (6 LEDs, 4 cols -> row 1 uses cols 3, 2).
            matrix.columns = 4;
            matrix.zigzag = true;
            matrix.reverse = false;
            const auto partial = Shape::samples(matrix, 6, full);
            QVERIFY(std::abs(partial[4].center.x() - 3.5 / 4.0) < 1e-9);
            QVERIFY(std::abs(partial[5].center.x() - 2.5 / 4.0) < 1e-9);

            // Fewer LEDs than columns adapts to 1 row of ledCount columns.
            matrix.columns = 8;
            matrix.zigzag = false;
            const auto small = Shape::samples(matrix, 2, full);
            QCOMPARE(small.size(), 2);
            QVERIFY(std::abs(small[0].center.x() - 0.25) < 1e-9);
            QVERIFY(std::abs(small[1].center.x() - 0.75) < 1e-9);
            QVERIFY(std::abs(small[0].center.y() - 0.5) < 1e-9);
        }

        // Shape::roundPlacement preserves center and makes a ring round on 320x200.
        {
            const Placement wide{0.25, 0.4, 0.5, 0.2, 0}; // 160x40 px centered at (0.5, 0.5)
            const Placement rounded = Shape::roundPlacement(wide, false);
            QVERIFY(std::abs((rounded.x + rounded.width / 2.0) - 0.5) < 1e-9);
            QVERIFY(std::abs((rounded.y + rounded.height / 2.0) - 0.5) < 1e-9);
            QVERIFY(std::abs(rounded.width * 320.0 - rounded.height * 200.0) < 1e-6);
            QVERIFY(std::abs(rounded.width * 320.0 - 80.0) < 1e-6);
            // Already-round placement stays identical.
            const Placement again = Shape::roundPlacement(rounded, false);
            QVERIFY(std::abs(again.width - rounded.width) < 1e-9);
            QVERIFY(std::abs(again.height - rounded.height) < 1e-9);
            // Rotation does not change what is round, because a ring only turns inside its box.
            const Placement rot90{0.1, 0.2, 0.5, 0.2, 90};
            const Placement rotRounded = Shape::roundPlacement(rot90, true);
            QVERIFY(std::abs(rotRounded.width * 320.0 - rotRounded.height * 200.0) < 1e-6);
        }
    }

    void samplingAccuracyAndUnchangedDefault()
    {
        const QImage cross = crossCanvas();
        const QImage quad = quadrantCanvas();

        // Without a shape, sampled colors are identical to default sampling.
        const auto strip = makeStripDevice("d", 4);
        const Placement full{0, 0, 1, 1, 0};
        QCOMPARE(Sampler::sample(quad, strip, full, Shape{}),
                 Sampler::sample(quad, strip, full));

        const auto zoned = makeZonedDevice("z", 4, 4);
        QCOMPARE(Sampler::sampleZones(quad, zoned, {}, full, {}),
                 Sampler::sampleZones(quad, zoned, {}, full));

        // Ring sampling over 12/3/6/9 o'clock color regions.
        Shape ring;
        ring.kind = Shape::Kind::Ring;
        const Placement roundBox{0.25, 0.1, 0.5, 0.8, 0}; // 160x160 px centered at (0.5, 0.5)
        const auto ringColors = Sampler::sample(cross, strip, roundBox, ring);
        QCOMPARE(ringColors.size(), 4);
        QVERIFY(qRed(ringColors[0]) > 200 && qGreen(ringColors[0]) < 40 && qBlue(ringColors[0]) < 40);
        QVERIFY(qGreen(ringColors[1]) > 200 && qRed(ringColors[1]) < 40 && qBlue(ringColors[1]) < 40);
        QVERIFY(qBlue(ringColors[2]) > 200 && qRed(ringColors[2]) < 40 && qGreen(ringColors[2]) < 40);
        QVERIFY(qRed(ringColors[3]) > 200 && qGreen(ringColors[3]) > 200 && qBlue(ringColors[3]) < 40);

        // Reversed ring swaps 3 o'clock and 9 o'clock.
        ring.reverse = true;
        const auto revRing = Sampler::sample(cross, strip, roundBox, ring);
        QCOMPARE(revRing[0], ringColors[0]);
        QCOMPARE(revRing[1], ringColors[3]);
        QCOMPARE(revRing[2], ringColors[2]);
        QCOMPARE(revRing[3], ringColors[1]);

        // Rotating by 90 degrees shifts LED 0 from top (red) to right (green).
        ring.reverse = false;
        Placement rotRing = roundBox;
        rotRing.rotation = 90;
        const auto rotColors = Sampler::sample(cross, strip, rotRing, ring);
        QVERIFY(qGreen(rotColors[0]) > 200 && qRed(rotColors[0]) < 40);

        // Frame sampling over 4-quadrant canvas on a square box: TL red, TR green, BR blue, BL yellow.
        Shape frame;
        frame.kind = Shape::Kind::Frame;
        const auto frameColors = Sampler::sample(quad, strip, roundBox, frame);
        QCOMPARE(frameColors[0], qRgb(240, 0, 0));
        QCOMPARE(frameColors[1], qRgb(0, 240, 0));
        QCOMPARE(frameColors[2], qRgb(0, 0, 240));
        QCOMPARE(frameColors[3], qRgb(240, 240, 0));

        frame.reverse = true;
        const auto revFrame = Sampler::sample(quad, strip, roundBox, frame);
        QCOMPARE(revFrame[0], qRgb(240, 0, 0));
        QCOMPARE(revFrame[1], qRgb(240, 240, 0));
        QCOMPARE(revFrame[2], qRgb(0, 0, 240));
        QCOMPARE(revFrame[3], qRgb(0, 240, 0));

        // 22-LED frame around the 320x200 canvas samples the 40 px border, not the white center.
        QImage borderCanvas(320, 200, QImage::Format_RGB32);
        borderCanvas.fill(qRgb(20, 220, 40));
        for (int y = 40; y < 160; ++y) {
            for (int x = 40; x < 280; ++x) {
                borderCanvas.setPixel(x, y, qRgb(255, 255, 255));
            }
        }
        frame.reverse = false;
        const auto border22 = Sampler::sample(borderCanvas, makeStripDevice("f", 22), full, frame);
        QCOMPARE(border22.size(), 22);
        for (const auto pixel : border22) {
            QCOMPARE(pixel, qRgb(20, 220, 40));
        }

        // Matrix 2x2 over quadrant canvas: normal vs zigzag vs reverse.
        Shape matrix;
        matrix.kind = Shape::Kind::Matrix;
        matrix.columns = 2;
        const auto matNormal = Sampler::sample(quad, strip, full, matrix);
        QCOMPARE(matNormal, QList<QRgb>({qRgb(240, 0, 0), qRgb(0, 240, 0),
                                         qRgb(240, 240, 0), qRgb(0, 0, 240)}));
        matrix.zigzag = true;
        const auto matZigzag = Sampler::sample(quad, strip, full, matrix);
        QCOMPARE(matZigzag, QList<QRgb>({qRgb(240, 0, 0), qRgb(0, 240, 0),
                                         qRgb(0, 0, 240), qRgb(240, 240, 0)}));
        matrix.reverse = true;
        const auto matZigzagRev = Sampler::sample(quad, strip, full, matrix);
        QCOMPARE(matZigzagRev, QList<QRgb>({qRgb(240, 240, 0), qRgb(0, 0, 240),
                                            qRgb(0, 240, 0), qRgb(240, 0, 0)}));

        // Unmoved zone (placement == seeded, empty zonePlacements) MUST still use its shape!
        QImage horizontalSplit(320, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y) {
            for (int x = 0; x < 320; ++x) {
                horizontalSplit.setPixel(x, y, y < 100 ? qRgb(240, 0, 0) : qRgb(0, 0, 240));
            }
        }
        // Without a shape, a 1D horizontal strip averages top+bottom equally -> purple (120, 0, 120).
        const auto unshaped = Sampler::sampleZones(horizontalSplit, zoned, {}, full, {});
        QCOMPARE(unshaped[0], qRgb(120, 0, 120));
        QCOMPARE(unshaped[2], qRgb(120, 0, 120));
        QCOMPARE(unshaped[4], qRgb(120, 0, 120));
        // With a 2-column matrix on unmoved "left" zone, row 0 samples red and row 1 samples blue,
        // while unshaped "right" zone stays bit-for-bit identical!
        Shape mat2;
        mat2.kind = Shape::Kind::Matrix;
        mat2.columns = 2;
        const auto shaped = Sampler::sampleZones(horizontalSplit, zoned, {}, full, {{"left", mat2}});
        QCOMPARE(shaped[0], qRgb(240, 0, 0));
        QCOMPARE(shaped[1], qRgb(240, 0, 0));
        QCOMPARE(shaped[2], qRgb(0, 0, 240));
        QCOMPARE(shaped[3], qRgb(0, 0, 240));
        for (int i = 4; i < 8; ++i) {
            QCOMPARE(shaped[i], unshaped[i]);
        }

        // Verify footprint averages neighboring pixels rather than point-sampling a single pixel.
        QImage checkerboard(320, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y) {
            for (int x = 0; x < 320; ++x) {
                checkerboard.setPixel(x, y, ((x + y) & 1) ? qRgb(200, 200, 200) : qRgb(0, 0, 0));
            }
        }
        const auto avgRing = Sampler::sample(checkerboard, strip, roundBox, ring);
        for (const auto pixel : avgRing) {
            QVERIFY2(qRed(pixel) > 80 && qRed(pixel) < 120, qPrintable(QString::number(qRed(pixel))));
        }
        // Calling twice hits the geometry cache and returns identical colors.
        QCOMPARE(Sampler::sample(checkerboard, strip, roundBox, ring), avgRing);
    }

    void frameKeepsDistinctSides()
    {
        Shape frame;
        frame.kind = Shape::Kind::Frame;
        const auto normal = Shape::samples(frame, 4, {0, 0, 1, 1, 0});
        QCOMPARE(normal.first().center, QPointF(65.0 / 320, 65.0 / 200));
        for (const Placement &box : {Placement{0, 0, 1, 0.1, 0}, Placement{0, 0, 0.05, 1, 0},
                                     Placement{0.1, 0.2, 0.8, 1e-7, 0},
                                     Placement{0, 0, 1, std::nextafter(320.0 / 600, 1.0), 0},
                                     Placement{-0.25, 0.2, 1, 0.1, 0}}) {
            for (int count : {4, 8, 13, 32}) {
                const auto points = Shape::samples(frame, count, box);
                QCOMPARE(points.size(), count);
                const auto first = points.first();
                const double w = (box.width - 2 * (first.center.x() - box.x)) * 320;
                const double h = (box.height - 2 * (first.center.y() - box.y)) * 200;
                QVERIFY(w > 0 && h > 0);
                const double spacing = 2 * (w + h) / count;
                for (int i = 0; i < count; ++i) {
                    for (int j = 0; j < i; ++j) {
                        QVERIFY(points[i].center != points[j].center);
                    }
                    QCOMPARE(2 * points[i].u.x() * 320, spacing);
                    QCOMPARE(2 * points[i].v.y() * 200, spacing);
                }
            }
        }
    }

    void unshapedPixelBoundaries()
    {
        const auto device = makeStripDevice("strip", 1);
        QImage image(320, 200, QImage::Format_RGB32);
        image.fill(Qt::black);
        for (int x = 0; x < image.width(); ++x) {
            image.setPixel(x, 11, qRgb(255, 255, 255));
        }
        const Placement repro{0, 0.017500000000000002, 1, 0.04, 0};
        QCOMPARE(Sampler::sample(image, device, repro).first(), qRgb(0, 0, 0));

        // A full-width grid cell on a row gradient isolates vertical rounding. The
        // pre-shape sampler used both the polygon bounds and the actual edge crossings.
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                image.setPixel(x, y, qRgb(y, y, y));
            }
        }
        for (int row = 0; row < 160; ++row) {
            for (int rows : {4, 7, 8, 11, 19, 32}) {
                const Placement p{0, (row + 0.5) / 200, 1, rows / 200.0, 0};
                const double center = p.y + p.height / 2;
                const double top = (center - p.height / 2) * 200;
                const double bottom = (center + p.height / 2) * 200;
                const QPolygonF corners{{0, top}, {320, top}, {320, bottom}, {0, bottom}};
                const auto bounds = corners.boundingRect();
                int sum = 0, count = 0;
                for (int y = 0; y < 200; ++y) {
                    if (y + 0.5 >= bounds.top() && y + 0.5 < bounds.bottom() && y + 0.5 < bottom) {
                        sum += y;
                        ++count;
                    }
                }
                const int mean = sum / count;
                QCOMPARE(Sampler::sample(image, device, p).first(), qRgb(mean, mean, mean));
            }
        }
    }

    void unshapedFallbackPixel()
    {
        QImage image(1, 1, QImage::Format_ARGB32_Premultiplied);
        image.fill(qRgba(60, 30, 10, 128));
        const Placement tiny{0, 0, 0.02, 0.02, 0};
        QCOMPARE(Sampler::sample(image, makeStripDevice("strip", 1), tiny).first(), image.pixel(0, 0));
    }

    void temporarilyMissingZone_data()
    {
        QTest::addColumn<bool>("restore");
        QTest::newRow("setShape") << false;
        QTest::newRow("restore") << true;
    }

    void temporarilyMissingZone()
    {
        QFETCH(bool, restore);
        const QString id = "virtual:0";
        const QStringList paths{root.filePath("changing")};
        addVirtual(0);
        start(paths);
        const QJsonObject ring{{"type", "ring"}}, frame{{"type", "frame"}};
        call("layout.setShape", {{"id", id}, {"zone", "left"}, {"shape", ring}});
        call("layout.restore", {{"devices", QJsonObject{{id, QJsonObject{
            {"customZoneNames", QJsonObject{{"left", "Fan"}}}}}}}});
        call("devices.setProperty", {{"id", id}, {"property", "ledCount"}, {"value", 1}});
        const auto zones = [&] { return call("layout.zones", {{"id", id}})[id].toObject()["zones"].toArray(); };
        QTRY_COMPARE(zones().size(), 1);
        const auto edit = [&](const QString &zone, const QString &error = {}) {
            if (restore) {
                const QJsonObject patch{{"zoneShapes", QJsonObject{{zone, frame}}}};
                call("layout.restore", {{"devices", QJsonObject{{id, patch}}}}, error);
            } else {
                call("layout.setShape", {{"id", id}, {"zone", zone}, {"shape", frame}}, error);
            }
        };
        edit("right");
        edit("left", "invalid_params");
        stop();
        start(paths);
        call("devices.setProperty", {{"id", id}, {"property", "ledCount"}, {"value", 8}});
        QTRY_COMPARE(zones().size(), 2);
        const auto returned = zones();
        QCOMPARE(returned[0].toObject()["shape"].toObject()["type"], "ring");
        QCOMPARE(returned[0].toObject()["customName"], "Fan");
        QCOMPARE(returned[1].toObject()["shape"].toObject()["type"], "frame");
        QVERIFY(!QFileInfo::exists(config + "/layout.json.bad"));
    }

    void restoreUnpluggedShapeWithoutName()
    {
        const QString id = "virtual:0";
        const QJsonObject saved{{"version", 1}, {"placements", QJsonObject{
            {id, Layout::json({0.1, 0.2, 0.4, 0.2, 0})}}}};
        write(config + "/layout.json", QJsonDocument(saved).toJson());
        start({root.filePath("unzoned")});
        const QJsonObject patch{{"placement", QJsonValue::Null}, {"zones", QJsonValue::Null},
                                {"shape", QJsonObject{{"type", "frame"}}}};
        call("layout.restore", {{"devices", QJsonObject{{id, patch}}}});
        stop();
        start({root.filePath("unzoned")});
        const auto entry = call("layout.get")[id].toObject();
        QCOMPARE(entry["shape"].toObject()["type"], "frame");
        QCOMPARE(entry["name"], id);
        QCOMPARE(entry["automatic"], true);
        QVERIFY(!QFileInfo::exists(config + "/layout.json.bad"));
    }

    void daemonZonedShapesLifecycle()
    {
        addVirtual(0);
        start({root.filePath("zoned")});
        const QString id = "virtual:0";
        const auto layoutFile = config + "/layout.json";

        // Whole-device shape is rejected on a zoned device; unknown zone/device fail cleanly.
        call("layout.setShape", {{"id", id}, {"shape", QJsonObject{{"type", "ring"}}}}, "invalid_params");
        call("layout.setShape", {{"id", id}, {"zone", "missing"},
                                 {"shape", QJsonObject{{"type", "ring"}}}}, "invalid_params");
        call("layout.setShape", {{"id", "missing:0"}, {"zone", "left"},
                                 {"shape", QJsonObject{{"type", "ring"}}}}, "device_not_found");
        call("layout.setShape", {{"id", id}, {"zone", "left"},
                                 {"shape", QJsonObject{{"type", "bogus"}}}}, "invalid_params");

        // Save a baseline profile before setting any shapes.
        call("profile.save", {{"name", "Base"}});
        const auto wholeBefore = call("layout.get")[id].toObject();

        // Set Ring on "left" BEFORE splitting: whole placement stays untouched, shape is persisted.
        const auto preSplit = call("layout.setShape", {{"id", id}, {"zone", "left"},
                                                       {"shape", QJsonObject{{"type", "ring"}}}});
        QCOMPARE(preSplit["split"].toBool(), false);
        QCOMPARE(preSplit["zones"].toArray().first().toObject()["shape"].toObject()["type"], "ring");
        QCOMPARE(call("layout.get")[id].toObject(), wholeBefore);
        QCOMPARE(call("layout.get", {{"includeZones", true}})[id].toObject()["zoneShapes"]
                     .toObject()["left"].toObject()["type"], "ring");
        // Profile unsavedChanges stays false (shape is hardware description, placement untouched).
        QCOMPARE(call("status")["unsavedChanges"], false);

        // First split applies round placement adjustment to "left" around its seeded center,
        // leaving unshaped "right" at its seeded placement.
        const auto splitResult = call("layout.split", {{"id", id}});
        QCOMPARE(splitResult["split"].toBool(), true);
        const auto splitZones = splitResult["zones"].toArray();
        const auto leftZone = splitZones[0].toObject();
        const auto rightZone = splitZones[1].toObject();
        QVERIFY(std::abs(leftZone["width"].toDouble() * 320.0
                         - leftZone["height"].toDouble() * 200.0) < 1e-6);
        QVERIFY(std::abs(rightZone["width"].toDouble() * 320.0
                         - rightZone["height"].toDouble() * 200.0) > 1.0);
        // Whole placement is still untouched!
        QCOMPARE(call("layout.get")[id].toObject(), wholeBefore);

        // User can resize the Ring zone afterwards; rejoin + split preserves both resize and shape.
        const auto resized = Layout::json({0.1, 0.1, 0.4, 0.15, 30});
        call("layout.set", {{"id", id}, {"zone", "left"}, {"placement", resized}});
        call("layout.rejoin", {{"id", id}});
        const auto resplit = call("layout.split", {{"id", id}});
        const auto leftResplit = resplit["zones"].toArray()[0].toObject();
        QCOMPARE(leftResplit["width"].toDouble(), 0.4);
        QCOMPARE(leftResplit["height"].toDouble(), 0.15);
        QCOMPARE(leftResplit["rotation"].toDouble(), 30.0);
        QCOMPARE(leftResplit["shape"].toObject()["type"], "ring");

        // Toggling reverse on an already-Ring zone keeps the user's custom resize.
        call("layout.setShape", {{"id", id}, {"zone", "left"},
                                 {"shape", QJsonObject{{"type", "ring"}, {"reverse", true}}}});
        const auto afterRev = call("layout.zones", {{"id", id}})[id].toObject()["zones"].toArray()[0].toObject();
        QCOMPARE(afterRev["width"].toDouble(), 0.4);
        QCOMPARE(afterRev["shape"].toObject()["reverse"], true);

        // Switching "right" (non-Ring) to Ring while already split adjusts its placement to round!
        call("layout.setShape", {{"id", id}, {"zone", "right"},
                                 {"shape", QJsonObject{{"type", "ring"}}}});
        const auto rightRounded = call("layout.zones", {{"id", id}})[id].toObject()["zones"].toArray()[1].toObject();
        QVERIFY(std::abs(rightRounded["width"].toDouble() * 320.0
                         - rightRounded["height"].toDouble() * 200.0) < 1e-6);

        // Choosing Ring while rejoined rounds the placement kept for the next split.
        call("layout.setShape", {{"id", id}, {"zone", "right"}, {"shape", QJsonValue::Null}});
        call("layout.set", {{"id", id}, {"zone", "right"},
                            {"placement", Layout::json({0.5, 0.1, 0.4, 0.15, 0})}});
        call("layout.rejoin", {{"id", id}});
        call("layout.setShape", {{"id", id}, {"zone", "right"},
                                 {"shape", QJsonObject{{"type", "ring"}}}});
        QCOMPARE(call("layout.get")[id].toObject(), wholeBefore);
        const auto rightAgain = call("layout.split", {{"id", id}})["zones"].toArray()[1].toObject();
        QVERIFY(std::abs(rightAgain["width"].toDouble() * 320.0
                         - rightAgain["height"].toDouble() * 200.0) < 1e-6);

        // A shape left from before the plugin declared zones does not block restoring them.
        Shape stale;
        stale.kind = Shape::Kind::Frame;
        daemon->m_deviceShapes.insert(id, stale);
        call("layout.restore", {{"devices", QJsonObject{{id, QJsonObject{
            {"zoneShapes", QJsonObject{{"right", QJsonObject{{"type", "ring"}}}}}}}}}});
        QCOMPARE(daemon->m_deviceShapes.value(id), stale);
        QVERIFY(!call("layout.get")[id].toObject().contains("shape"));
        QCOMPARE(call("layout.zones", {{"id", id}})[id].toObject()["zones"].toArray()[1]
                     .toObject()["shape"].toObject()["type"], "ring");

        // Atomic write rollback: block layout.json and switch "left" to frame -> neither changes.
        const auto beforeFail = call("layout.get", {{"includeZones", true}});
        const auto diskBeforeFail = read(layoutFile);
        QVERIFY(!diskBeforeFail.isEmpty());
        QVERIFY(QFile::rename(layoutFile, layoutFile + ".saved"));
        QVERIFY(QDir().mkdir(layoutFile));
        call("layout.setShape", {{"id", id}, {"zone", "left"},
                                 {"shape", QJsonObject{{"type", "frame"}}}}, "layout_io_error");
        // layout.restore with shape patch also rolls back on failed save.
        call("layout.restore", {{"devices", QJsonObject{{id, QJsonObject{
            {"zoneShapes", QJsonObject{{"left", QJsonObject{{"type", "frame"}}}}}}}}}}, "layout_io_error");
        QVERIFY(QDir().rmdir(layoutFile));
        QVERIFY(QFile::rename(layoutFile + ".saved", layoutFile));
        QCOMPARE(call("layout.get", {{"includeZones", true}}), beforeFail);
        QCOMPARE(read(layoutFile), diskBeforeFail);

        // layout.reset (zone, device, all) preserves shapes like custom zone names.
        call("layout.reset", {{"id", id}, {"zone", "left"}});
        QCOMPARE(call("layout.zones", {{"id", id}})[id].toObject()["zones"].toArray()[0]
                     .toObject()["shape"].toObject()["type"], "ring");
        call("layout.reset", {{"id", id}});
        QCOMPARE(call("layout.zones", {{"id", id}})[id].toObject()["zones"].toArray()[0]
                     .toObject()["shape"].toObject()["type"], "ring");
        call("layout.reset");
        QCOMPARE(call("layout.zones", {{"id", id}})[id].toObject()["zones"].toArray()[0]
                     .toObject()["shape"].toObject()["type"], "ring");

        // Profile save/apply never captures or alters shapes.
        call("layout.setShape", {{"id", id}, {"zone", "right"},
                                 {"shape", QJsonObject{{"type", "matrix"}, {"columns", 2}, {"zigzag", true}}}});
        const auto savedProfile = call("profile.save", {{"name", "WithSplit"}})["activeProfile"].toObject();
        const auto profileBytes = read(config + "/profiles/" + savedProfile["id"].toString() + ".json");
        QVERIFY(!profileBytes.contains("zoneShapes"));
        QVERIFY(!profileBytes.contains("\"shapes\""));
        call("layout.setShape", {{"id", id}, {"zone", "right"},
                                 {"shape", QJsonObject{{"type", "frame"}, {"reverse", true}}}});
        QCOMPARE(call("status")["unsavedChanges"], false);
        call("profile.apply", {{"name", "WithSplit"}});
        QCOMPARE(call("layout.zones", {{"id", id}})[id].toObject()["zones"].toArray()[1]
                     .toObject()["shape"].toObject()["type"], "frame");

        // Daemon restart + unplug + replug + LED count changes (including 1 LED).
        stop();
        devices.removeEndpoint(id);
        start({root.filePath("zoned")});
        const auto unpluggedZones = call("layout.zones", {{"id", id}})[id].toObject()["zones"].toArray();
        QCOMPARE(unpluggedZones.size(), 2);
        QCOMPARE(unpluggedZones[0].toObject()["shape"].toObject()["type"], "ring");
        QCOMPARE(unpluggedZones[1].toObject()["shape"].toObject()["type"], "frame");

        // Unplugged device remembered only by shape is omitted from new profiles.
        const auto awayProfile = call("profile.save", {{"name", "Away"}})["activeProfile"].toObject();
        QVERIFY(!read(config + "/profiles/" + awayProfile["id"].toString() + ".json").contains(id.toUtf8()));

        addVirtual(0);
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"].toInt(), 1);
        call("layout.split", {{"id", id}});
        // Shrink LED count to 1 (left has 0 LEDs, right has 1 LED) then back to 8.
        call("devices.setProperty", {{"id", id}, {"property", "ledCount"}, {"value", 1}});
        QTRY_COMPARE(call("devices.get", {{"id", id}})["ledCount"].toInt(), 1);
        call("devices.setProperty", {{"id", id}, {"property", "ledCount"}, {"value", 8}});
        QTRY_COMPARE(call("devices.get", {{"id", id}})["ledCount"].toInt(), 8);
        QCOMPARE(call("layout.zones", {{"id", id}})[id].toObject()["zones"].toArray()[0]
                     .toObject()["shape"].toObject()["type"], "ring");

        // layout.restore patch: set/clear zoneShapes atomically alongside geometry.
        call("layout.restore", {{"devices", QJsonObject{{id, QJsonObject{
            {"placement", Layout::json({0.1, 0.2, 0.5, 0.3, 15})},
            {"zones", QJsonObject{{"split", true},
                                  {"placements", QJsonObject{{"left", Layout::json({0.2, 0.2, 0.25, 0.4, 45})}}}}},
            {"zoneShapes", QJsonObject{{"left", QJsonValue::Null},
                                       {"right", QJsonObject{{"type", "matrix"}, {"columns", 2}}}}}
        }}}}});
        const auto restored = call("layout.get", {{"includeZones", true}})[id].toObject();
        QCOMPARE(restored["rotation"].toDouble(), 15.0);
        QVERIFY(!restored["zoneShapes"].toObject().contains("left"));
        QCOMPARE(restored["zoneShapes"].toObject()["right"].toObject()["columns"].toInt(), 2);
    }

    void daemonUnzonedDeviceAndLegacyFiles()
    {
        // 1. Legacy layout.json without shapes/zoneShapes loads cleanly with no backup.
        const auto layoutFile = config + "/layout.json";
        const QJsonObject legacy{
            {"version", 1},
            {"placements", QJsonObject{{"virtual:0", Layout::json({0.1, 0.2, 0.4, 0.2, 0})}}},
            {"names", QJsonObject{{"virtual:0", "Virtual Single"}}}
        };
        write(layoutFile, QJsonDocument(legacy).toJson());
        addVirtual(0);
        start({root.filePath("unzoned")});
        const QString id = "virtual:0";
        QVERIFY(!QFileInfo::exists(layoutFile + ".bad"));
        QVERIFY(!call("layout.get")[id].toObject().contains("shape"));

        // 2. Unzoned device rejects --zone, accepts whole-device shape, adjusts placement on Ring.
        call("layout.setShape", {{"id", id}, {"zone", "left"},
                                 {"shape", QJsonObject{{"type", "ring"}}}}, "invalid_params");
        const auto updated = call("layout.setShape", {{"id", id},
                                                      {"shape", QJsonObject{{"type", "ring"}}}});
        QCOMPARE(updated["shape"].toObject()["type"], "ring");
        QVERIFY(std::abs(updated["width"].toDouble() * 320.0
                         - updated["height"].toDouble() * 200.0) < 1e-6);

        // 3. LED count adapts to 0 and 1 LEDs and back to 8 while keeping shape.
        call("devices.setProperty", {{"id", id}, {"property", "ledCount"}, {"value", 0}});
        QTRY_COMPARE(call("devices.get", {{"id", id}})["ledCount"].toInt(), 0);
        call("devices.setProperty", {{"id", id}, {"property", "ledCount"}, {"value", 1}});
        QTRY_COMPARE(call("devices.get", {{"id", id}})["ledCount"].toInt(), 1);
        call("devices.setProperty", {{"id", id}, {"property", "ledCount"}, {"value", 8}});
        QTRY_COMPARE(call("devices.get", {{"id", id}})["ledCount"].toInt(), 8);
        QCOMPARE(call("layout.get")[id].toObject()["shape"].toObject()["type"], "ring");

        // 4. Verify live sampled frames differ between line and matrix on a vertical gradient.
        call("output.set", {{"brightness", 1}, {"gamma", 1}});
        call("effect.set", {{"id", "gradient"}, {"parameters", QJsonObject{
            {"from", "#ff0000"}, {"to", "#0000ff"}, {"angle", 90}, {"speed", 0}}}});
        call("layout.set", {{"id", id}, {"placement", Layout::json({0, 0, 1, 1, 0})}});
        call("layout.setShape", {{"id", id}, {"shape", QJsonObject{{"type", "line"}}}});
        QTest::qWait(150);
        const auto linePacket = devices.packets(id).last().bytes;
        call("layout.setShape", {{"id", id}, {"shape", QJsonObject{
            {"type", "matrix"}, {"columns", 4}}}});
        QTRY_VERIFY(devices.packets(id).last().bytes != linePacket);
        const auto matPacket = devices.packets(id).last().bytes;
        // Packet header 0xb5 + 8 * 3 RGB bytes = 25 bytes.
        // Row 0 (LED 0) is near top (red), Row 1 (LED 4) is near bottom (blue).
        QCOMPARE(matPacket.size(), 25);
        QVERIFY(uchar(matPacket[1]) > uchar(matPacket[3]));       // LED 0 red > blue
        QVERIFY(uchar(matPacket[1 + 4 * 3 + 2]) > uchar(matPacket[1 + 4 * 3])); // LED 4 blue > red

        // 5. Corrupt shapes in layout.json are backed up while valid shapes survive.
        stop();
        auto corrupt = QJsonDocument::fromJson(read(layoutFile)).object();
        auto shapes = corrupt["shapes"].toObject();
        shapes.insert("bad:0", QJsonObject{{"type", "nope"}});
        corrupt.insert("shapes", shapes);
        write(layoutFile, QJsonDocument(corrupt).toJson());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Invalid saved device shapes.*"));
        start({root.filePath("unzoned")});
        QVERIFY(QFileInfo::exists(layoutFile + ".bad"));
        QCOMPARE(call("layout.get")[id].toObject()["shape"].toObject()["type"], "matrix");

        // 6. Hand-written {"type":"ring"} without explicit reverse loads cleanly without .bad.
        stop();
        QFile::remove(layoutFile + ".bad");
        auto compact = QJsonDocument::fromJson(read(layoutFile)).object();
        compact.insert("shapes", QJsonObject{{id, QJsonObject{{"type", "ring"}}}});
        write(layoutFile, QJsonDocument(compact).toJson());
        start({root.filePath("unzoned")});
        QVERIFY(!QFileInfo::exists(layoutFile + ".bad"));
        QCOMPARE(call("layout.get")[id].toObject()["shape"].toObject()["type"], "ring");
    }

    void cliShapes()
    {
        // 1. CLI parser unit checks.
        const auto showAll = Cli::parse({"layout", "shape", "--json"});
        QCOMPARE(showAll.command, Cli::Command::Layout);
        QCOMPARE(showAll.layoutAction, Cli::LayoutAction::Shape);
        QVERIFY(showAll.json);
        QVERIFY(!showAll.shapeSet);

        const auto setRing = Cli::parse({"layout", "shape", "virtual:0", "--zone", "left",
                                         "ring", "--reverse", "--json"});
        QCOMPARE(setRing.command, Cli::Command::Layout);
        QCOMPARE(setRing.layoutAction, Cli::LayoutAction::Shape);
        QCOMPARE(setRing.device, QString("virtual:0"));
        QCOMPARE(setRing.zone, QString("left"));
        QVERIFY(setRing.shapeSet);
        QCOMPARE(setRing.shape.toObject(), QJsonObject({{"type", "ring"}, {"reverse", true}}));

        const auto setMatrix = Cli::parse({"layout", "shape", "virtual:0", "matrix",
                                           "--columns", "4", "--zigzag", "--reverse"});
        QCOMPARE(setMatrix.command, Cli::Command::Layout);
        QCOMPARE(setMatrix.shape.toObject(),
                 QJsonObject({{"type", "matrix"}, {"columns", 4}, {"zigzag", true}, {"reverse", true}}));

        const auto clearFlag = Cli::parse({"layout", "shape", "virtual:0", "--zone", "left", "--clear"});
        QCOMPARE(clearFlag.command, Cli::Command::Layout);
        QVERIFY(clearFlag.shapeSet);
        QCOMPARE(clearFlag.shape.toObject(), QJsonObject({{"type", "line"}}));

        const QList<QStringList> invalidArgs{
            {"layout", "shape", "--zone", "left"},
            {"layout", "shape", "--clear"},
            {"layout", "shape", "virtual:0", "--reverse"},
            {"layout", "shape", "virtual:0", "--columns", "4"},
            {"layout", "shape", "virtual:0", "circle"},
            {"layout", "shape", "virtual:0", "line", "--reverse"},
            {"layout", "shape", "virtual:0", "ring", "--columns", "4"},
            {"layout", "shape", "virtual:0", "frame", "--zigzag"},
            {"layout", "shape", "virtual:0", "matrix"},
            {"layout", "shape", "virtual:0", "matrix", "--columns", "0"},
            {"layout", "shape", "virtual:0", "matrix", "--columns", "abc"},
            {"layout", "shape", "virtual:0", "--clear", "ring"},
            {"layout", "shape", "virtual:0", "--clear", "--reverse"},
            {"layout", "shape", "virtual:0", "ring", "extra"}
        };
        for (const auto &args : invalidArgs) {
            const auto parsed = Cli::parse(args);
            QCOMPARE(parsed.command, Cli::Command::Error);
            QVERIFY(!parsed.error.isEmpty());
        }

        // 2. End-to-end CLI binary against a live daemon.
        const auto binary = QFINDTESTDATA("../build/omaneon");
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("XDG_RUNTIME_DIR", root.path());
        QByteArray output, error;
        const auto run = [&](const QStringList &args) {
            QProcess process;
            process.setProcessEnvironment(env);
            process.start(binary, args);
            QElapsedTimer timer;
            timer.start();
            while (process.state() != QProcess::NotRunning && timer.elapsed() < 5000) {
                QTest::qWait(5);
            }
            output = process.readAllStandardOutput();
            error = process.readAllStandardError();
            return process.state() == QProcess::NotRunning ? process.exitCode() : -1;
        };

        // Invalid syntax exits 2; daemon not running exits 3.
        QCOMPARE(run({"layout", "shape", "virtual:0", "bogus"}), 2);
        QVERIFY(!error.isEmpty());
        QCOMPARE(run({"layout", "shape", "--json"}), 3);

        // Zoned device CLI flow.
        addVirtual(0);
        start({root.filePath("zoned")});
        QCOMPARE(run({"layout", "shape", "--json"}), 0);
        auto allJson = QJsonDocument::fromJson(output).object();
        QCOMPARE(allJson["virtual:0"].toObject()["zones"].toObject()["left"].toObject()["type"], "line");

        QCOMPARE(run({"layout", "shape", "virtual:0", "ring"}), 1);
        QVERIFY(!error.isEmpty());

        QCOMPARE(run({"layout", "shape", "virtual:0", "--zone", "left", "ring", "--reverse", "--json"}), 0);
        QCOMPARE(QJsonDocument::fromJson(output).object()["virtual:0"].toObject()["zones"]
                     .toObject()["left"].toObject(),
                 QJsonObject({{"type", "ring"}, {"reverse", true}}));

        QCOMPARE(run({"layout", "shape", "virtual:0", "--zone", "right",
                      "matrix", "--columns", "2", "--zigzag", "--json"}), 0);
        QCOMPARE(run({"layout", "shape", "virtual:0"}), 0);
        QVERIFY(output.contains("virtual:0\tleft\tring (reverse)\n"));
        QVERIFY(output.contains("virtual:0\tright\tmatrix (columns=2, zigzag)\n"));

        QCOMPARE(run({"layout", "shape", "virtual:0", "--zone", "left", "--clear", "--json"}), 0);
        QCOMPARE(QJsonDocument::fromJson(output).object()["virtual:0"].toObject()["zones"]
                     .toObject()["left"].toObject()["type"], "line");
        stop();

        // The same ID can alternate between whole-device and zone shapes.
        start({root.filePath("unzoned")});
        QCOMPARE(run({"layout", "shape", "virtual:0", "frame", "--json"}), 0);
        const auto frame = QJsonDocument::fromJson(output).object();
        QCOMPARE(frame["virtual:0"].toObject()["shape"].toObject()["type"], "frame");
        QCOMPARE(run({"layout", "shape", "virtual:0", "--json"}), 0);
        QCOMPARE(QJsonDocument::fromJson(output).object(), frame);
        stop();
        start({root.filePath("unzoned")});
        QCOMPARE(run({"layout", "shape", "--json"}), 0);
        QCOMPARE(QJsonDocument::fromJson(output).object(), frame);
        stop();
        start({root.filePath("zoned")});
        QCOMPARE(run({"layout", "shape", "virtual:0", "--json"}), 0);
        QCOMPARE(QJsonDocument::fromJson(output).object()["virtual:0"].toObject()["zones"]
                     .toObject()["right"].toObject()["type"], "matrix");
        QCOMPARE(run({"layout", "shape", "virtual:0", "--zone", "left", "ring"}), 0);
        stop();
        start({root.filePath("unzoned")});
        QCOMPARE(run({"layout", "shape", "--json"}), 0);
        QCOMPARE(QJsonDocument::fromJson(output).object(), frame);
        QVERIFY(!QFileInfo::exists(config + "/layout.json.bad"));
        stop();

        // Unzoned device CLI flow (show, set, edit placement, clear) in a fresh config dir.
        config = root.filePath(QUuid::createUuid().toString(QUuid::Id128));
        QVERIFY(QDir().mkpath(config));
        qputenv("OMANEON_CONFIG_DIR", config.toUtf8());
        start({root.filePath("unzoned")});
        QCOMPARE(run({"layout", "shape", "virtual:0", "--zone", "left", "ring"}), 1);
        QVERIFY(!error.isEmpty());

        QCOMPARE(run({"layout", "shape", "virtual:0", "frame", "--reverse", "--json"}), 0);
        QCOMPARE(QJsonDocument::fromJson(output).object()["virtual:0"].toObject()["shape"].toObject(),
                 QJsonObject({{"type", "frame"}, {"reverse", true}}));

        QCOMPARE(run({"layout", "shape", "virtual:0"}), 0);
        QVERIFY(output.contains("virtual:0\t-\tframe (reverse)\n"));

        // Whole-device placement edit still works while a shape is set.
        QCOMPARE(run({"layout", "virtual:0", "x=0.2", "--json"}), 0);
        QCOMPARE(QJsonDocument::fromJson(output).object()["virtual:0"].toObject()["x"].toDouble(), 0.2);

        QCOMPARE(run({"layout", "shape", "virtual:0", "line", "--json"}), 0);
        QCOMPARE(QJsonDocument::fromJson(output).object()["virtual:0"].toObject()["shape"]
                     .toObject()["type"], "line");
    }
};

int runShapeTests(int argc, char **argv)
{
    ShapeTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "shape_tests.moc"
