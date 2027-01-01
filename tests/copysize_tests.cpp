#include "daemon.h"
#include "daemonclient.h"
#include "layout.h"
#include "layouteditor.h"
#include "shape.h"
#include "theme.h"
#include "translator.h"
#include "virtualenumerator.h"
#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <qpa/qwindowsysteminterface.h>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>
#include <cmath>
#include <functional>

namespace {
constexpr const char *ThreeZonePlugin = R"JS(
// Source: original test fixture for Omaneon.
export function Name() { return "Virtual Fans"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [12, 1]; }
export function LedNames() {
    const names = [];
    for (let i = 1; i <= 12; ++i) names.push("LED " + i);
    return names;
}
export function LedPositions() {
    const pos = [];
    for (let i = 0; i < 12; ++i) pos.push([i, 0]);
    return pos;
}
export function Zones() {
    return [
        {id: "fan1", name: "Fan 1", size: [4, 1], leds: [0, 1, 2, 3], positions: [[0, 0], [1, 0], [2, 0], [3, 0]]},
        {id: "fan2", name: "Fan 2", size: [4, 1], leds: [4, 5, 6, 7], positions: [[0, 0], [1, 0], [2, 0], [3, 0]]},
        {id: "fan3", name: "Fan 3", size: [4, 1], leds: [8, 9, 10, 11], positions: [[0, 0], [1, 0], [2, 0], [3, 0]]}
    ];
}
export function Initialize() {}
export function Render() {
    const rgb = device.colors();
    device.write([0xb6].concat(rgb), rgb.length + 1);
}
export function Shutdown() {}
)JS";

constexpr const char *UnzonedPlugin = R"JS(
// Source: original test fixture for Omaneon.
export function Name() { return "Virtual Strip"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [8, 1]; }
export function LedNames() {
    const names = [];
    for (let i = 1; i <= 8; ++i) names.push("LED " + i);
    return names;
}
export function LedPositions() {
    const pos = [];
    for (let i = 0; i < 8; ++i) pos.push([i, 0]);
    return pos;
}
export function Initialize() {}
export function Render() {
    const rgb = device.colors();
    device.write([0xb7].concat(rgb), rgb.length + 1);
}
export function Shutdown() {}
)JS";
class SocketProxy : public QObject
{
public:
    using Intercept = std::function<bool(const QJsonObject &, QLocalSocket *)>;
    QLocalServer server;
    QString upstreamPath;
    Intercept onRequest;

    bool start(const QString &proxyPath, const QString &daemonPath)
    {
        upstreamPath = daemonPath;
        QLocalServer::removeServer(proxyPath);
        if (!server.listen(proxyPath)) {
            return false;
        }
        connect(&server, &QLocalServer::newConnection, this, [this] {
            while (auto *client = server.nextPendingConnection()) {
                auto *upstream = new QLocalSocket(client);
                auto clientBuf = std::make_shared<QByteArray>();
                connect(client, &QLocalSocket::readyRead, client, [this, client, upstream, clientBuf] {
                    *clientBuf += client->readAll();
                    while (true) {
                        const qsizetype nl = clientBuf->indexOf('\n');
                        if (nl < 0) {
                            break;
                        }
                        const QByteArray line = clientBuf->left(nl + 1);
                        clientBuf->remove(0, nl + 1);
                        const auto req = QJsonDocument::fromJson(line).object();
                        if (onRequest && onRequest(req, client)) {
                            continue;
                        }
                        upstream->write(line);
                    }
                });
                connect(upstream, &QLocalSocket::readyRead, client, [client, upstream] {
                    client->write(upstream->readAll());
                });
                connect(client, &QLocalSocket::disconnected, upstream, &QLocalSocket::disconnectFromServer);
                connect(upstream, &QLocalSocket::disconnected, client, &QLocalSocket::disconnectFromServer);
                upstream->connectToServer(upstreamPath);
            }
        });
        return true;
    }
};
}

class CopySizeTests : public QObject
{
    Q_OBJECT
    QTemporaryDir root;
    VirtualEnumerator devices;
    std::unique_ptr<Daemon> daemon;
    QString config;

    static void write(const QString &path, const QByteArray &data)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(data), data.size());
    }

    void addVirtual(int index)
    {
        DeviceEndpoint endpoint;
        endpoint.bus = "virtual";
        endpoint.path = QString::number(index);
        devices.addEndpoint(endpoint);
    }

    void start(const QStringList &pluginDirs)
    {
        const QString socket = root.filePath("omaneon/daemon.sock");
        QDir().mkpath(QFileInfo(socket).path());
        qputenv("OMANEON_EFFECT_PATH", QFile::encodeName(QFINDTESTDATA("../effects")));
        daemon = std::make_unique<Daemon>(socket, &devices, pluginDirs);
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"].toInt(),
                     devices.endpoints().size());
    }

    QJsonValue callValue(const QString &method, const QJsonObject &params = {}, QString *errorOut = nullptr)
    {
        QLocalSocket socket;
        socket.connectToServer(root.filePath("omaneon/daemon.sock"));
        QElapsedTimer timer;
        timer.start();
        while (socket.state() != QLocalSocket::ConnectedState && timer.elapsed() < 2000) {
            QTest::qWait(1);
        }
        if (socket.state() != QLocalSocket::ConnectedState) {
            if (errorOut) *errorOut = socket.errorString();
            return {};
        }
        const QJsonObject req{{"id", "1"}, {"method", method}, {"params", params}};
        socket.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n');
        socket.flush();
        while (!socket.canReadLine() && timer.elapsed() < 2000) {
            QTest::qWait(1);
        }
        if (!socket.canReadLine()) {
            if (errorOut) *errorOut = "timeout";
            return {};
        }
        const auto obj = QJsonDocument::fromJson(socket.readLine()).object();
        if (obj.contains("error")) {
            if (errorOut) *errorOut = obj["error"].toObject()["message"].toString();
            return {};
        }
        return obj["result"];
    }

    QJsonObject call(const QString &method, const QJsonObject &params = {})
    {
        QString error;
        const auto result = callValue(method, params, &error);
        if (!error.isEmpty()) {
            qWarning() << method << "failed:" << error;
        }
        return result.toObject();
    }

    QJsonObject fullLayout()
    {
        return call("layout.get", {{"includeZones", true}, {"includeGroups", true},
                                   {"includeOrder", true}, {"includeHidden", true}});
    }

    static QQuickItem *findItem(QQuickItem *rootItem, const QString &name)
    {
        if (!rootItem) {
            return nullptr;
        }
        if (rootItem->objectName() == name) {
            return rootItem;
        }
        for (auto *child : rootItem->childItems()) {
            if (auto *found = findItem(child, name)) {
                return found;
            }
        }
        return nullptr;
    }

    static void sendKey(QQuickWindow *window, Qt::Key key, Qt::KeyboardModifiers mods = {},
                        bool autoRepeat = false)
    {
        QString text;
        if (key >= Qt::Key_A && key <= Qt::Key_Z
            && !(mods & (Qt::ControlModifier | Qt::MetaModifier | Qt::AltModifier))) {
            const char base = (mods & Qt::ShiftModifier) ? 'A' : 'a';
            text = QString(QChar(base + (key - Qt::Key_A)));
        }
        QWindowSystemInterface::handleKeyEvent(window, QEvent::KeyPress, key, mods, text, autoRepeat);
        QWindowSystemInterface::handleKeyEvent(window, QEvent::KeyRelease, key, Qt::NoModifier, text, false);
        QCoreApplication::processEvents();
    }

    static QPointF centerOf(const Placement &p)
    {
        return Layout::map(p, {0.5, 0.5});
    }

private slots:
    void initTestCase()
    {
        QVERIFY(root.isValid());
        QDir(root.path()).mkdir("zoned");
        QDir(root.path()).mkdir("unzoned");
        write(root.filePath("zoned/fans.js"), ThreeZonePlugin);
        write(root.filePath("unzoned/strip.js"), UnzonedPlugin);
    }

    void init()
    {
        config = root.filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
        QVERIFY(QDir().mkpath(config));
        qputenv("OMANEON_CONFIG_DIR", config.toUtf8());
        qputenv("OMANEON_THEME_DIR", config.toUtf8());
    }

    void cleanup()
    {
        daemon.reset();
        for (const auto &ep : devices.endpoints()) {
            devices.removeEndpoint(ep.id());
        }
    }

    void pasteZonesDevicesGroupsShapesAndUndo()
    {
        for (int i = 0; i < 3; ++i) {
            addVirtual(i);
        }
        start({root.filePath("zoned")});

        // Split virtual:0 with seeded placements and virtual:1 with automatic (unplaced) zones;
        // keep virtual:2 unsplit (cannot have shape).
        call("layout.split", {{"id", "virtual:0"}});
        call("layout.restore", {{"devices", QJsonObject{{"virtual:1", QJsonObject{
            {"placement", QJsonValue::Null},
            {"zones", QJsonObject{{"split", true}, {"placements", QJsonObject{}}}}
        }}}}});
        const Layout::Target f1{"virtual:0", "fan1"};
        const Layout::Target f2{"virtual:0", "fan2"};
        const Layout::Target f3{"virtual:0", "fan3"};
        const Layout::Target g1{"virtual:1", "fan1"};
        const Layout::Target g2{"virtual:1", "fan2"};
        const Layout::Target whole{"virtual:2", {}};

        // Give fan1 a non-square ring so we verify paste does NOT round to a circle.
        const Placement srcPlacement{0.10, 0.15, 0.30, 0.16, 45.0};
        const Shape srcRing{Shape::Kind::Ring, 1, false, true};
        call("layout.setShape", {{"id", f1.device}, {"zone", f1.zone}, {"shape", srcRing.toJson()}});
        call("layout.set", {{"id", f1.device}, {"zone", f1.zone}, {"placement", Layout::json(srcPlacement)}});
        // Set distinct centers, sizes, rotations and shapes on targets.
        const Placement pF2{0.50, 0.20, 0.12, 0.10, 10.0};
        const Placement pF3{0.70, 0.60, 0.18, 0.08, 20.0};
        const Placement pG1{0.20, 0.65, 0.22, 0.14, 90.0};
        const Placement pWhole{0.55, 0.55, 0.24, 0.10, 15.0};
        call("layout.set", {{"id", f2.device}, {"zone", f2.zone}, {"placement", Layout::json(pF2)}});
        call("layout.set", {{"id", f3.device}, {"zone", f3.zone}, {"placement", Layout::json(pF3)}});
        call("layout.set", {{"id", g1.device}, {"zone", g1.zone}, {"placement", Layout::json(pG1)}});
        call("layout.set", {{"id", whole.device}, {"placement", Layout::json(pWhole)}});
        call("layout.setShape", {{"id", f2.device}, {"zone", f2.zone},
                                 {"shape", Shape{Shape::Kind::Frame, 1, false, false}.toJson()}});
        // Set custom zone name and stacking order to verify they are never overwritten.
        const Layout::Order order{f1, f2, f3, g1, g2, whole};
        call("layout.restore", {
            {"devices", QJsonObject{{f2.device, QJsonObject{
                {"customZoneNames", QJsonObject{{f2.zone, "Rear fan"}}}
            }}}},
            {"order", Layout::orderToJson(order)}
        });

        SocketProxy proxy;
        const QString proxyPath = root.filePath("omaneon/proxy.sock");
        QVERIFY(proxy.start(proxyPath, root.filePath("omaneon/daemon.sock")));
        int restoreCalls = 0;
        QJsonObject lastRestoreParams;
        proxy.onRequest = [&](const QJsonObject &req, QLocalSocket *) {
            if (req["method"].toString() == "layout.restore") {
                ++restoreCalls;
                lastRestoreParams = req["params"].toObject();
            }
            return false;
        };

        DaemonClient client(proxyPath);
        client.startMonitoring(30);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_VERIFY(editor.m_placements.contains(f1) && editor.m_placements.contains(g2)
                    && editor.m_placements.contains(whole));
        QTRY_COMPARE(editor.m_placements.value(f1), srcPlacement);
        QTRY_COMPARE(editor.shapeFor(f1), srcRing);
        QVERIFY(!editor.hasCopiedSize());
        QVERIFY(!editor.canPasteSize());
        QVERIFY(!editor.canPasteShape());

        // Copy from f1 (single zone).
        editor.select(f1.device, f1.zone);
        QVERIFY(editor.canCopySize());
        editor.copySize();
        QVERIFY(editor.hasCopiedSize());
        QVERIFY(editor.canPasteSize());
        QVERIFY(editor.canPasteShape());

        // Pasting onto f1 itself changes nothing and creates no undo step.
        const int undo0 = client.m_undo.size();
        const auto rev0 = client.m_layoutRevision;
        editor.pasteSize(false);
        editor.pasteSize(true);
        QCOMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.m_undo.size(), undo0);
        QCOMPARE(client.m_layoutRevision, rev0);

        // Mutate source f1 after copy: the copied snapshot must stay fixed!
        call("layout.set", {{"id", f1.device}, {"zone", f1.zone},
                            {"placement", Layout::json({0.05, 0.05, 0.45, 0.45, 180.0})}});
        call("layout.setShape", {{"id", f1.device}, {"zone", f1.zone},
                                 {"shape", Shape{Shape::Kind::Matrix, 2, true, false}.toJson()}});
        QTRY_COMPARE(editor.m_placements.value(f1).width, 0.45);
        QTRY_COMPARE(editor.shapeFor(f1).kind, Shape::Kind::Matrix);

        // Paste size ONLY onto f2, f3 (same controller), g1 (other controller) and whole (unsplit).
        const auto beforePasteSize = fullLayout();
        editor.setSelection({f2, f3, g1, whole}, f2);
        QVERIFY(!editor.canCopySize());
        QVERIFY(editor.canPasteSize());
        QVERIFY(editor.canPasteShape());

        const QPointF cF2 = centerOf(pF2);
        const QPointF cF3 = centerOf(pF3);
        const QPointF cG1 = centerOf(pG1);
        const QPointF cWhole = centerOf(pWhole);

        editor.pasteSize(false);
        QCOMPARE(client.m_layoutPending, 1);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.m_undo.size(), undo0 + 1);

        for (const auto &[target, expectedCenter] : QList<QPair<Layout::Target, QPointF>>{
                 {f2, cF2}, {f3, cF3}, {g1, cG1}, {whole, cWhole}}) {
            const Placement p = editor.m_placements.value(target);
            QCOMPARE(p.width, srcPlacement.width);
            QCOMPARE(p.height, srcPlacement.height);
            QCOMPARE(p.rotation, srcPlacement.rotation);
            QVERIFY(QLineF(centerOf(p), expectedCenter).length() < 1e-12);
        }
        // Shapes must remain untouched by size-only paste!
        QCOMPARE(editor.shapeFor(f2).kind, Shape::Kind::Frame);
        QCOMPARE(editor.shapeFor(f3).kind, Shape::Kind::Line);
        QCOMPARE(editor.shapeFor(g1).kind, Shape::Kind::Line);

        // Undo size-only paste -> restores everything in 1 step.
        client.undoLayout();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(fullLayout(), beforePasteSize);

        // Now paste size AND shape onto {f2, f3, g1, g2 (automatic zone!), whole (unsplit zoned)}.
        // Watch layout.restore request count to confirm ONE single request with merged zoneShapes!
        restoreCalls = 0;
        lastRestoreParams = {};

        const QPointF cG2 = centerOf(editor.m_placements.value(g2));
        editor.setSelection({f2, f3, g1, g2, whole}, f2);
        QVERIFY(editor.canPasteShape());
        editor.pasteSize(true);
        QCOMPARE(client.m_layoutPending, 1);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(restoreCalls, 1);
        // Verify zones of the same controller merged into one zoneShapes object!
        const auto reqDevices = lastRestoreParams["devices"].toObject();
        QCOMPARE(reqDevices[f2.device].toObject()["zoneShapes"].toObject().size(), 2);
        QVERIFY(reqDevices[f2.device].toObject()["zoneShapes"].toObject().contains("fan2"));
        QVERIFY(reqDevices[f2.device].toObject()["zoneShapes"].toObject().contains("fan3"));
        QCOMPARE(reqDevices[g1.device].toObject()["zoneShapes"].toObject().size(), 2);
        QVERIFY(!reqDevices.contains(whole.device)); // unsplit zoned device got no shape patch
        QCOMPARE(lastRestoreParams["placements"].toArray().size(), 5);
        QCOMPARE(client.m_undo.size(), undo0 + 1);
        QVERIFY(client.error().isEmpty());

        // Exact copied non-square ring dimensions preserved (not rounded!), centers preserved, shapes applied!
        for (const auto &[target, expectedCenter] : QList<QPair<Layout::Target, QPointF>>{
                 {f2, cF2}, {f3, cF3}, {g1, cG1}, {g2, cG2}, {whole, cWhole}}) {
            const Placement p = editor.m_placements.value(target);
            QCOMPARE(p.width, srcPlacement.width);
            QCOMPARE(p.height, srcPlacement.height);
            QCOMPARE(p.rotation, srcPlacement.rotation);
            QVERIFY(QLineF(centerOf(p), expectedCenter).length() < 1e-12);
        }
        QCOMPARE(editor.shapeFor(f2), srcRing);
        QCOMPARE(editor.shapeFor(f3), srcRing);
        QCOMPARE(editor.shapeFor(g1), srcRing);
        QCOMPARE(editor.shapeFor(g2), srcRing);
        // Automatic zone g2 is now explicit in daemon layout.
        QVERIFY(fullLayout()["devices"].toObject()[g2.device].toObject()["zoneLayout"]
                    .toObject()["placements"].toObject().contains(g2.zone));
        // Custom zone name and stacking order preserved!
        QCOMPARE(fullLayout()["devices"].toObject()[f2.device].toObject()["customZoneNames"]
                     .toObject()[f2.zone].toString(), QString("Rear fan"));
        QCOMPARE(fullLayout()["order"].toArray(), Layout::orderToJson(order));

        // Undo paste-with-shape in ONE step -> restores shapes, placements, and g2 back to automatic!
        const auto afterPasteShape = fullLayout();
        restoreCalls = 0;
        client.undoLayout();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(restoreCalls, 1);
        QCOMPARE(fullLayout(), beforePasteSize);
        QVERIFY(!fullLayout()["devices"].toObject()[g2.device].toObject()["zoneLayout"]
                     .toObject()["placements"].toObject().contains(g2.zone));

        // Redo paste-with-shape in ONE step -> restores everything cleanly!
        restoreCalls = 0;
        client.redoLayout();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(restoreCalls, 1);
        QCOMPARE(fullLayout(), afterPasteShape);

        // Matrix shape with options (columns, zigzag, reverse) pastes cleanly.
        const Shape srcMatrix{Shape::Kind::Matrix, 3, true, true};
        call("layout.setShape", {{"id", f1.device}, {"zone", f1.zone}, {"shape", srcMatrix.toJson()}});
        QTRY_COMPARE(editor.shapeFor(f1), srcMatrix);
        editor.select(f1.device, f1.zone);
        editor.copySize();
        editor.setSelection({f2, g1}, f2);
        editor.pasteSize(true);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor.shapeFor(f2), srcMatrix);
        QCOMPARE(editor.shapeFor(g1), srcMatrix);

        // Only unsplit zoned device selected -> canPasteSize is true, canPasteShape is false!
        editor.select(whole.device, {});
        QVERIFY(editor.canPasteSize());
        QVERIFY(!editor.canPasteShape());

        // Copy FROM unsplit zoned device (cannot have a shape) -> canPasteShape is false even on zones!
        editor.copySize();
        editor.select(f2.device, f2.zone);
        QVERIFY(editor.canPasteSize());
        QVERIFY(!editor.canPasteShape());
        const auto beforeNoShapePaste = fullLayout();
        editor.pasteSize(true); // disabled, must do nothing
        QCOMPARE(client.m_layoutPending, 0);
        QCOMPARE(fullLayout(), beforeNoShapePaste);

        // Group test: group {f2, f3}, rotate group to 30 degrees, copy isolated f1, paste onto group.
        // Group's stored rotation must stay 30 degrees while members get f1's size, rotation & shape!
        editor.setSelection({f2, f3}, f2);
        editor.group();
        QTRY_COMPARE(client.m_layoutPending, 0);
        const QString groupId = client.groups().firstKey();
        editor.selectGroup(groupId);
        editor.manipulate("rotate", 30.0, 0, true);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.groups().value(groupId).rotation, 30.0);
        QVERIFY(!editor.canCopySize()); // whole group cannot be copied

        // Isolate a member of the group -> CAN copy from isolated member!
        editor.selectMember(f2.device, f2.zone);
        QVERIFY(editor.canCopySize());
        editor.copySize();

        // Copy from f1 (matrix, 0.45x0.45, rot 180) and paste onto the whole group.
        editor.select(f1.device, f1.zone);
        editor.copySize();
        editor.selectGroup(groupId);
        const QPointF grpF2Center = centerOf(editor.m_placements.value(f2));
        const QPointF grpF3Center = centerOf(editor.m_placements.value(f3));
        editor.pasteSize(true);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.groups().value(groupId).rotation, 30.0); // group rotation unchanged!
        QCOMPARE(editor.m_placements.value(f2).width, 0.45);
        QCOMPARE(editor.m_placements.value(f2).height, 0.45);
        QCOMPARE(editor.m_placements.value(f2).rotation, 180.0);
        QCOMPARE(editor.m_placements.value(f3).width, 0.45);
        QCOMPARE(editor.m_placements.value(f3).height, 0.45);
        QCOMPARE(editor.m_placements.value(f3).rotation, 180.0);
        QVERIFY(QLineF(centerOf(editor.m_placements.value(f2)), grpF2Center).length() < 1e-12);
        QVERIFY(QLineF(centerOf(editor.m_placements.value(f3)), grpF3Center).length() < 1e-12);
    }

    void automaticPlacementsLimitsAndEdgeCenters()
    {
        addVirtual(0);
        addVirtual(1);
        start({root.filePath("zoned")});

        // Split virtual:0 so we have tiny zones; keep virtual:1 as a whole device.
        call("layout.split", {{"id", "virtual:0"}});
        const Layout::Target z1{"virtual:0", "fan1"};
        const Layout::Target z2{"virtual:0", "fan2"};
        const Layout::Target dev1{"virtual:1", {}};

        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        client.startMonitoring(30);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_VERIFY(editor.m_placements.contains(z1) && editor.m_placements.contains(dev1));

        // Copying from an automatic whole device uses its effective shown size.
        QVERIFY(fullLayout()["devices"].toObject()[dev1.device].toObject()["automatic"].toBool());
        const Placement autoWhole = editor.m_placements.value(dev1);
        editor.select(dev1.device, {});
        editor.copySize();
        editor.select(z1.device, z1.zone);
        const QPointF z1Center = centerOf(editor.m_placements.value(z1));
        editor.pasteSize(false);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor.m_placements.value(z1).width, autoWhole.width);
        QCOMPARE(editor.m_placements.value(z1).height, autoWhole.height);
        QCOMPARE(editor.m_placements.value(z1).rotation, autoWhole.rotation);
        QVERIFY(QLineF(centerOf(editor.m_placements.value(z1)), z1Center).length() < 1e-12);

        // Pasting onto an automatic whole device stores an explicit placement; undo returns it to automatic.
        const Placement bigZone{0.2, 0.2, 0.35, 0.22, 60.0};
        call("layout.set", {{"id", z1.device}, {"zone", z1.zone}, {"placement", Layout::json(bigZone)}});
        QTRY_COMPARE(editor.m_placements.value(z1), bigZone);
        editor.select(z1.device, z1.zone);
        editor.copySize();

        editor.select(dev1.device, {});
        const QPointF dev1Center = centerOf(editor.m_placements.value(dev1));
        editor.pasteSize(false);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(!fullLayout()["devices"].toObject()[dev1.device].toObject()["automatic"].toBool());
        QCOMPARE(editor.m_placements.value(dev1).width, bigZone.width);
        QCOMPARE(editor.m_placements.value(dev1).height, bigZone.height);
        QCOMPARE(editor.m_placements.value(dev1).rotation, bigZone.rotation);
        QVERIFY(QLineF(centerOf(editor.m_placements.value(dev1)), dev1Center).length() < 1e-12);
        client.undoLayout();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(fullLayout()["devices"].toObject()[dev1.device].toObject()["automatic"].toBool());

        // Center right on the canvas edge works for both whole device (0, 1) and zone (-3, 4)!
        const Placement edgeDev{-0.05, 1.0 - 0.04, 0.10, 0.08, 0.0}; // center (0.0, 1.0)
        const Placement edgeZone{-3.0 - 0.05, 4.0 - 0.04, 0.10, 0.08, 0.0}; // center (-3.0, 4.0)
        call("layout.set", {{"id", dev1.device}, {"placement", Layout::json(edgeDev)}});
        call("layout.set", {{"id", z2.device}, {"zone", z2.zone}, {"placement", Layout::json(edgeZone)}});
        QTRY_COMPARE(editor.m_placements.value(dev1), edgeDev);
        QTRY_COMPARE(editor.m_placements.value(z2), edgeZone);

        // Paste a size with tricky binary fraction (0.3, 0.7) onto edge-centered items!
        const Placement tricky{0.1, 0.1, 0.3, 0.7, 33.0};
        call("layout.set", {{"id", z1.device}, {"zone", z1.zone}, {"placement", Layout::json(tricky)}});
        QTRY_COMPARE(editor.m_placements.value(z1), tricky);
        editor.select(z1.device, z1.zone);
        editor.copySize();
        editor.setSelection({dev1, z2}, dev1);
        QVERIFY(editor.canPasteSize());
        editor.pasteSize(false);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(client.error().isEmpty());
        QCOMPARE(editor.m_placements.value(dev1).width, 0.3);
        QCOMPARE(editor.m_placements.value(dev1).height, 0.7);
        QVERIFY(QLineF(centerOf(editor.m_placements.value(dev1)), QPointF(0.0, 1.0)).length() < 1e-12);
        QCOMPARE(editor.m_placements.value(z2).width, 0.3);
        QCOMPARE(editor.m_placements.value(z2).height, 0.7);
        QVERIFY(QLineF(centerOf(editor.m_placements.value(z2)), QPointF(-3.0, 4.0)).length() < 1e-12);

        // Tiny zone (< 0.02) copied: valid for another zone, rejected atomically when selection includes whole device!
        const Placement tinyZone{0.2, 0.2, 0.01, 0.015, 12.0};
        call("layout.set", {{"id", z1.device}, {"zone", z1.zone}, {"placement", Layout::json(tinyZone)}});
        QTRY_COMPARE(editor.m_placements.value(z1), tinyZone);
        editor.select(z1.device, z1.zone);
        editor.copySize();

        // Valid on z2 alone:
        editor.select(z2.device, z2.zone);
        QVERIFY(editor.canPasteSize());
        // Disabled on whole device alone:
        editor.select(dev1.device, {});
        QVERIFY(!editor.canPasteSize());
        QVERIFY(!editor.canPasteShape());
        // Disabled on mixed selection {dev1, z2}: must NOT apply partially to z2!
        editor.setSelection({dev1, z2}, dev1);
        QVERIFY(!editor.canPasteSize());
        QVERIFY(!editor.canPasteShape());
        const auto beforeBlocked = fullLayout();
        const int undoBeforeBlocked = client.m_undo.size();
        editor.pasteSize(false);
        editor.pasteSize(true);
        QCOMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.m_undo.size(), undoBeforeBlocked);
        QCOMPARE(fullLayout(), beforeBlocked);
    }

    void rejectedMultiShapeRestoreAndRepair()
    {
        for (int i = 0; i < 3; ++i) {
            addVirtual(i);
        }
        start({root.filePath("unzoned")});

        const Layout::Target d0{"virtual:0", {}};
        const Layout::Target d1{"virtual:1", {}};
        const Layout::Target d2{"virtual:2", {}};
        const Placement p0{0.10, 0.15, 0.30, 0.18, 25.0};
        const Placement p1{0.45, 0.20, 0.15, 0.12, 0.0};
        const Placement p2{0.65, 0.55, 0.20, 0.10, 0.0};
        const Shape ring{Shape::Kind::Ring, 1, false, true};
        call("layout.setShape", {{"id", d0.device}, {"shape", ring.toJson()}});
        call("layout.set", {{"id", d0.device}, {"placement", Layout::json(p0)}});
        call("layout.set", {{"id", d1.device}, {"placement", Layout::json(p1)}});
        call("layout.set", {{"id", d2.device}, {"placement", Layout::json(p2)}});

        SocketProxy proxy;
        const QString proxyPath = root.filePath("omaneon/reject-proxy.sock");
        QVERIFY(proxy.start(proxyPath, root.filePath("omaneon/daemon.sock")));
        DaemonClient client(proxyPath);
        client.startMonitoring(30);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_COMPARE(editor.m_placements.value(d0), p0);
        QTRY_COMPARE(editor.m_placements.value(d1), p1);
        QTRY_COMPARE(editor.m_placements.value(d2), p2);
        QTRY_COMPARE(editor.shapeFor(d0), ring);

        const auto initial = fullLayout();
        editor.select(d0.device, {});
        editor.copySize();

        // 1. Simple rejected multi-shape paste: nothing changes, no undo step!
        proxy.onRequest = [](const QJsonObject &req, QLocalSocket *sock) {
            if (req["method"].toString() == "layout.restore") {
                const QJsonObject err{{"id", req["id"]},
                    {"error", QJsonObject{{"code", "layout_io_error"}, {"message", "Simulated failure"}}}};
                sock->write(QJsonDocument(err).toJson(QJsonDocument::Compact) + '\n');
                return true;
            }
            return false;
        };
        editor.setSelection({d1, d2}, d1);
        editor.pasteSize(true);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(!client.error().isEmpty());
        QCOMPARE(client.m_undo.size(), 0);
        QCOMPARE(editor.m_placements.value(d1), p1);
        QCOMPARE(editor.m_placements.value(d2), p2);
        QCOMPARE(editor.shapeFor(d1).kind, Shape::Kind::Line);
        QCOMPARE(editor.shapeFor(d2).kind, Shape::Kind::Line);
        QCOMPARE(fullLayout(), initial);

        // 2. Rejected multi-shape paste with a LATER edit already in flight on d1 (shape -> Frame)
        //    and another edit on d2 (placement move):
        //    d2's shape must roll back to Line, d1's Frame edit must have its before.shape repaired to Line,
        //    and undoing both later edits must return cleanly to the initial daemon state!
        int restoreCount = 0;
        proxy.onRequest = [&](const QJsonObject &req, QLocalSocket *sock) {
            if (req["method"].toString() == "layout.restore" && ++restoreCount == 1) {
                const QJsonObject err{{"id", req["id"]},
                    {"error", QJsonObject{{"code", "layout_io_error"}, {"message", "First paste rejected"}}}};
                sock->write(QJsonDocument(err).toJson(QJsonDocument::Compact) + '\n');
                return true;
            }
            return false;
        };
        editor.setSelection({d1, d2}, d1);
        editor.pasteSize(true); // call 1 (rejected)
        // While call 1 is in flight, queue a shape change on d1 (Frame) and a placement move on d2.
        client.setShape(d1, Shape{Shape::Kind::Frame, 1, false, false}); // call 2 (accepted)
        const Placement movedD2{0.50, 0.50, 0.22, 0.14, 10.0};
        client.setItems({{d2, movedD2}}, true); // layout.set (accepted, in following)
        QTRY_COMPARE(client.m_layoutPending, 0);

        QCOMPARE(client.m_undo.size(), 2);
        QCOMPARE(editor.shapeFor(d1).kind, Shape::Kind::Frame);
        QCOMPARE(editor.shapeFor(d2).kind, Shape::Kind::Line); // rolled back!
        QCOMPARE(editor.m_placements.value(d1), p1);           // rolled back!
        QCOMPARE(editor.m_placements.value(d2), movedD2);      // later move kept!

        // Undo both surviving edits -> exact match with initial state!
        proxy.onRequest = {};
        client.undoLayout();
        QTRY_COMPARE(client.m_layoutPending, 0);
        client.undoLayout();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.m_undo.size(), 0);
        QCOMPARE(fullLayout(), initial);
    }

    void windowShortcutsButtonsTextFieldsAndEdgeStates()
    {
        for (int i = 0; i < 3; ++i) {
            addVirtual(i);
        }
        start({root.filePath("zoned")});
        call("layout.split", {{"id", "virtual:0"}});
        const Layout::Target f1{"virtual:0", "fan1"};
        const Layout::Target f2{"virtual:0", "fan2"};
        const Layout::Target f3{"virtual:0", "fan3"};
        const Layout::Target dev1{"virtual:1", {}};

        const Placement pF1{0.10, 0.15, 0.28, 0.16, 40.0};
        const Placement pF2{0.48, 0.15, 0.12, 0.10, 0.0};
        const Placement pF3{0.72, 0.55, 0.14, 0.12, 15.0};
        const Shape srcFrame{Shape::Kind::Frame, 1, false, true};
        call("layout.setShape", {{"id", f1.device}, {"zone", f1.zone}, {"shape", srcFrame.toJson()}});
        call("layout.set", {{"id", f1.device}, {"zone", f1.zone}, {"placement", Layout::json(pF1)}});
        call("layout.set", {{"id", f2.device}, {"zone", f2.zone}, {"placement", Layout::json(pF2)}});
        call("layout.set", {{"id", f3.device}, {"zone", f3.zone}, {"placement", Layout::json(pF3)}});

        QVERIFY(QDir(config).mkdir("theme"));
        write(config + "/theme/colors.toml",
              "mode = \"dark\"\naccent = \"#7aa2f7\"\nbackground = \"#1a1b26\"\n"
              "lighter_background = \"#24283b\"\nforeground = \"#a9b1d6\"\n");
        Theme theme(config, nullptr, "/nonexistent/hyprctl");
        Translator translator(config + "/language", ":/i18n");
        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        client.startMonitoring(40);

        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1160, 800);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto *editor = window->findChild<LayoutEditor *>("layoutEditor");
        QVERIFY(editor);
        QTRY_VERIFY(!client.previewImage().isNull() && editor->m_placements.contains(f1)
                    && editor->m_placements.contains(dev1));
        QTRY_COMPARE(editor->m_placements.value(f1), pF1);

        auto item = [&](const QString &name) { return findItem(window->contentItem(), name); };

        // 1. Inspector buttons visibility before copy: Copy size visible, Paste buttons hidden.
        editor->select(f1.device, f1.zone);
        editor->forceActiveFocus();
        auto *copyBtn = item("copySizeButton");
        auto *pasteBtn = item("pasteSizeButton");
        auto *pasteShapeBtn = item("pasteSizeAndShapeButton");
        QVERIFY(copyBtn && pasteBtn && pasteShapeBtn);
        QVERIFY(copyBtn->isVisible() && copyBtn->isEnabled());
        QVERIFY(!pasteBtn->isVisible());
        QVERIFY(!pasteShapeBtn->isVisible());

        // 2. Super+C (Meta+C) copies, revealing Paste buttons; auto-repeat does not trigger.
        sendKey(window, Qt::Key_C, Qt::MetaModifier, true);
        QVERIFY(!editor->hasCopiedSize());
        sendKey(window, Qt::Key_C, Qt::ControlModifier, true);
        QVERIFY(!editor->hasCopiedSize());
        sendKey(window, Qt::Key_C, Qt::MetaModifier, false);
        QVERIFY(editor->hasCopiedSize());
        QVERIFY(pasteBtn->isVisible() && pasteBtn->isEnabled());
        QVERIFY(pasteShapeBtn->isVisible() && pasteShapeBtn->isEnabled());

        // Select f2, send auto-repeat Meta+V -> must NOT paste!
        editor->select(f2.device, f2.zone);
        sendKey(window, Qt::Key_V, Qt::MetaModifier, true);
        QCOMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->m_placements.value(f2), pF2);

        // Send non-repeat Meta+V -> pastes size & rotation only!
        sendKey(window, Qt::Key_V, Qt::MetaModifier, false);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->m_placements.value(f2).width, pF1.width);
        QCOMPARE(editor->m_placements.value(f2).height, pF1.height);
        QCOMPARE(editor->m_placements.value(f2).rotation, pF1.rotation);
        QCOMPARE(editor->shapeFor(f2).kind, Shape::Kind::Line);

        // Send auto-repeat Meta+Shift+V -> must NOT paste shape!
        sendKey(window, Qt::Key_V, Qt::MetaModifier | Qt::ShiftModifier, true);
        QCOMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->shapeFor(f2).kind, Shape::Kind::Line);

        // Send non-repeat Meta+Shift+V -> pastes shape as well!
        sendKey(window, Qt::Key_V, Qt::MetaModifier | Qt::ShiftModifier, false);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->shapeFor(f2), srcFrame);

        // 3. Ctrl+C / Ctrl+V / Ctrl+Shift+V (plus auto-repeat guard).
        editor->select(f1.device, f1.zone);
        sendKey(window, Qt::Key_C, Qt::ControlModifier, false);
        editor->select(f3.device, f3.zone);
        sendKey(window, Qt::Key_V, Qt::ControlModifier, true);
        QCOMPARE(editor->m_placements.value(f3), pF3);
        sendKey(window, Qt::Key_V, Qt::ControlModifier, false);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->m_placements.value(f3).width, pF1.width);
        QCOMPARE(editor->shapeFor(f3).kind, Shape::Kind::Line);
        sendKey(window, Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier, true);
        QCOMPARE(editor->shapeFor(f3).kind, Shape::Kind::Line);
        sendKey(window, Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier, false);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->shapeFor(f3), srcFrame);

        // 4. V and Shift+V still hide and show items, completely unaffected!
        editor->select(f3.device, f3.zone);
        sendKey(window, Qt::Key_V, Qt::NoModifier, false);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(client.hidden().count(f3) == 1);
        sendKey(window, Qt::Key_V, Qt::ShiftModifier, false);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(client.hidden().empty());

        // 5. Focused text field: Ctrl+V pastes text into the field and leaves layout untouched!
        //    Also test when field is NOT dirty (win.typing is true, win.editing is false).
        const Placement pDev1Before = editor->m_placements.value(dev1);
        editor->select(f2.device, f2.zone);
        auto *zoneField = item("zoneName");
        QVERIFY(zoneField && zoneField->isVisible());
        zoneField->forceActiveFocus();
        QVERIFY(!zoneField->property("dirty").toBool());
        QGuiApplication::clipboard()->setText("Top Intake");
        // Reset f2 placement first via daemon so pasting layout would change it if triggered.
        const Placement pF2Small{0.48, 0.15, 0.10, 0.08, 0.0};
        call("layout.set", {{"id", f2.device}, {"zone", f2.zone}, {"placement", Layout::json(pF2Small)}});
        QTRY_COMPARE(editor->m_placements.value(f2), pF2Small);
        const int undoBeforeTextPaste = client.m_undo.size();
        // Press Ctrl+V in focused text field -> pastes text, does NOT paste layout!
        QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
        QCOMPARE(zoneField->property("text").toString(), QString("Top Intake"));
        QCOMPARE(editor->m_placements.value(f2), pF2Small);
        QCOMPARE(client.m_undo.size(), undoBeforeTextPaste);
        // Ctrl+C in focused text field copies text and does NOT overwrite copied layout size!
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QGuiApplication::clipboard()->clear();
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QGuiApplication::clipboard()->text(), QString("Top Intake"));
        // Escape cancels zoneName edit and focus back to canvas; copied size must still be pF1 (0.28)!
        QTest::keyClick(window, Qt::Key_Escape);
        editor->forceActiveFocus();
        QCOMPARE(editor->m_placements.value(dev1), pDev1Before);

        // 6. Inspector buttons click matches keyboard shortcuts (also check compact 640x460!).
        editor->select(f1.device, f1.zone);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          copyBtn->mapToScene(copyBtn->boundingRect().center()).toPoint());
        editor->select(f2.device, f2.zone);
        QVERIFY(pasteShapeBtn->isVisible() && pasteShapeBtn->isEnabled());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          pasteBtn->mapToScene(pasteBtn->boundingRect().center()).toPoint());
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->m_placements.value(f2).width, pF1.width);
        QCOMPARE(editor->m_placements.value(f2).height, pF1.height);
        QCOMPARE(editor->m_placements.value(f2).rotation, pF1.rotation);
        // Reset f2 shape to Line, then click "Paste size and shape" button.
        call("layout.setShape", {{"id", f2.device}, {"zone", f2.zone}, {"shape", Shape{}.toJson()}});
        QTRY_COMPARE(editor->shapeFor(f2).kind, Shape::Kind::Line);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          pasteShapeBtn->mapToScene(pasteShapeBtn->boundingRect().center()).toPoint());
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->shapeFor(f2), srcFrame);

        // Multi-selection: Copy size hidden, Paste size & Paste size and shape visible!
        editor->setSelection({f2, f3}, f2);
        QVERIFY(!copyBtn->isVisible());
        QVERIFY(pasteBtn->isVisible() && pasteBtn->isEnabled());
        QVERIFY(pasteShapeBtn->isVisible() && pasteShapeBtn->isEnabled());

        // Unsplit zoned device alone: Paste size enabled, Paste size and shape disabled!
        editor->select(dev1.device, {});
        QVERIFY(copyBtn->isVisible() && copyBtn->isEnabled());
        QVERIFY(pasteBtn->isVisible() && pasteBtn->isEnabled());
        QVERIFY(pasteShapeBtn->isVisible() && !pasteShapeBtn->isEnabled());

        // Compact layout check: buttons fit cleanly without warnings.
        window->resize(640, 460);
        window->setProperty("compactTab", "inspector");
        QTest::qWait(80);
        QVERIFY(copyBtn->isVisible());
        QVERIFY(pasteBtn->isVisible());
        QVERIFY(pasteShapeBtn->isVisible());
        window->resize(1160, 800);
        QTest::qWait(80);

        // 7. Disabled with help overlay open, profile menu open, Devices page, canvas drag, and disconnect!
        editor->select(f2.device, f2.zone);
        call("layout.set", {{"id", f2.device}, {"zone", f2.zone}, {"placement", Layout::json(pF2Small)}});
        QTRY_COMPARE(editor->m_placements.value(f2), pF2Small);

        // Help overlay open (also verify ShortcutsOverlay includes Super-first entries!)
        window->setProperty("helpVisible", true);
        auto *helpOverlay = window->findChild<QQuickItem *>("shortcutHelp");
        QVERIFY(helpOverlay && helpOverlay->isVisible());
        sendKey(window, Qt::Key_V, Qt::MetaModifier, false);
        sendKey(window, Qt::Key_V, Qt::ControlModifier, false);
        QCOMPARE(editor->m_placements.value(f2), pF2Small);
        // Check ShortcutsOverlay entries list directly for Super-first keys.
        QQuickItem *overlayRoot = helpOverlay->parentItem();
        QVERIFY(overlayRoot);
        const auto entries = overlayRoot->property("entries").toList();
        bool foundCopy = false, foundPaste = false, foundPasteShape = false;
        for (const auto &v : entries) {
            const auto keys = v.toMap()["keys"].toString();
            if (keys == "Super+C / Ctrl+C") foundCopy = true;
            if (keys == "Super+V / Ctrl+V") foundPaste = true;
            if (keys == "Super+Shift+V / Ctrl+Shift+V") foundPasteShape = true;
        }
        QVERIFY(foundCopy && foundPaste && foundPasteShape);
        window->setProperty("helpVisible", false);

        // Profile menu open
        auto *profileBtn = item("profileButton");
        QVERIFY(profileBtn);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          profileBtn->mapToScene(profileBtn->boundingRect().center()).toPoint());
        auto *profileMenu = window->findChild<QObject *>("profileMenu");
        QVERIFY(profileMenu);
        QTRY_VERIFY(profileMenu->property("visible").toBool());
        sendKey(window, Qt::Key_V, Qt::MetaModifier, false);
        sendKey(window, Qt::Key_V, Qt::ControlModifier, false);
        QCOMPARE(editor->m_placements.value(f2), pF2Small);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!profileMenu->property("visible").toBool());

        // Outside Lights page (Devices page)
        window->setProperty("page", "devices");
        sendKey(window, Qt::Key_V, Qt::MetaModifier, false);
        sendKey(window, Qt::Key_V, Qt::ControlModifier, false);
        QCOMPARE(editor->m_placements.value(f2), pF2Small);
        window->setProperty("page", "lights");

        // During a canvas drag: canCopySize / canPasteSize / canPasteShape all false!
        editor->forceActiveFocus();
        const QPoint startPt = editor->mapToScene(
            editor->pixel(centerOf(editor->m_placements.value(f2)))).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, startPt);
        QTest::mouseMove(window, startPt + QPoint(20, 0));
        QVERIFY(!editor->canCopySize());
        QVERIFY(!editor->canPasteSize());
        QVERIFY(!editor->canPasteShape());
        sendKey(window, Qt::Key_V, Qt::ControlModifier, false);
        QCOMPARE(editor->m_placements.value(f2).width, pF2Small.width);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, startPt + QPoint(20, 0));
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(editor->canCopySize());
        QVERIFY(editor->canPasteSize());

        // Disconnected: shortcuts disabled (and copy persists in window!).
        daemon.reset();
        QTRY_VERIFY(!client.connected());
        QVERIFY(editor->hasCopiedSize());
        sendKey(window, Qt::Key_V, Qt::MetaModifier, false);
        sendKey(window, Qt::Key_V, Qt::ControlModifier, false);
        QCOMPARE(client.m_layoutPending, 0);

        QVERIFY2(warnings.isEmpty(), qPrintable(QString("QML warnings: %1").arg(warnings.size())));
    }
};

int runCopySizeTests(int argc, char **argv)
{
    CopySizeTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "copysize_tests.moc"
