#include "daemon.h"
#include "daemonclient.h"
#include "layout.h"
#include "layouteditor.h"
#include "profiles.h"
#include "theme.h"
#include "translator.h"
#include "virtualenumerator.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>
#include <functional>

class OrderTests : public QObject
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
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        return file.readAll();
    }

    static void write(const QString &fileName, const QByteArray &data)
    {
        QFile file(fileName);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(data), data.size());
    }

    void add(int index)
    {
        DeviceEndpoint endpoint;
        endpoint.bus = "virtual";
        endpoint.path = QString::number(index);
        devices.addEndpoint(endpoint);
    }

    void start()
    {
        daemon = std::make_unique<Daemon>(root.filePath("omaneon/daemon.sock"), &devices,
                                          QStringList{root.filePath("plugins")});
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

private slots:
    void initTestCase()
    {
        QVERIFY(root.isValid());
        QVERIFY(QDir().mkpath(root.filePath("plugins")));
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), root.filePath("plugins/virtual.js")));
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
        qputenv("OMANEON_CONFIG_DIR", previousConfig);
        qputenv("OMANEON_THEME_DIR", previousTheme);
    }

    void pureOverlap()
    {
        QVERIFY(Layout::overlaps({0.1, 0.1, 0.4, 0.4, 0}, {0.3, 0.3, 0.4, 0.4, 0}));
        QVERIFY(Layout::overlaps({0.2, 0.2, 0.4, 0.4, 0}, {0.2, 0.2, 0.4, 0.4, 0}));
        QVERIFY(Layout::overlaps({0.1, 0.1, 0.6, 0.6, 0}, {0.2, 0.2, 0.2, 0.2, 0}));
        QVERIFY(!Layout::overlaps({0.0, 0.0, 0.2, 0.2, 0}, {0.3, 0.3, 0.2, 0.2, 0}));
        // Adjacent edge-touching boxes (such as split zones) do not overlap.
        QVERIFY(!Layout::overlaps({0.1, 0.2, 0.3, 0.2, 0}, {0.4, 0.2, 0.3, 0.2, 0}));
        const QJsonObject device{
            {"size", QJsonArray{4, 1}},
            {"leds", QJsonArray{
                QJsonObject{{"x", 0}, {"y", 0}}, QJsonObject{{"x", 1}, {"y", 0}},
                QJsonObject{{"x", 2}, {"y", 0}}, QJsonObject{{"x", 3}, {"y", 0}}
            }}
        };
        const QJsonObject left{
            {"size", QJsonArray{2, 1}}, {"leds", QJsonArray{0, 1}},
            {"positions", QJsonArray{QJsonArray{0, 0}, QJsonArray{1, 0}}}
        };
        const QJsonObject right{
            {"size", QJsonArray{2, 1}}, {"leds", QJsonArray{2, 3}},
            {"positions", QJsonArray{QJsonArray{0, 0}, QJsonArray{1, 0}}}
        };
        const Placement whole{0.2, 0.3, 0.6, 0.2, 35};
        QVERIFY(!Layout::overlaps(Layout::zonePlacementFromWhole(device, left, whole),
                                  Layout::zonePlacementFromWhole(device, right, whole)));

        // Two thin 45-degree rotated bars whose AABBs overlap while their rotated polygons do not.
        const Placement barA{0.1, 0.45, 0.6, 0.05, 45};
        const Placement barB{0.35, 0.2, 0.6, 0.05, 45};
        QVERIFY(Layout::polygon(barA).boundingRect().intersects(Layout::polygon(barB).boundingRect()));
        QVERIFY(!Layout::overlaps(barA, barB));

        // Rotating barB to -45 degrees makes the two bars cross at their centers.
        const Placement crossed{0.1, 0.45, 0.6, 0.05, -45};
        QVERIFY(Layout::overlaps(barA, crossed));
    }

    void pureStackingAndReorder()
    {
        using T = Layout::Target;
        using A = Layout::OrderAction;
        const T a{"a", {}}, b{"b", {}}, c{"c", {}}, d{"d", {}}, e{"e", {}};
        const T z1{"z", "1"}, z2{"z", "2"};

        // Unordered items keep ascending (device, zone) order below ordered ones.
        Layout::Items items{
            {a, {0.1, 0.1, 0.4, 0.4, 0}},
            {b, {0.7, 0.7, 0.2, 0.2, 0}}, // disjoint from a, c, d
            {c, {0.2, 0.2, 0.4, 0.4, 0}},
            {d, {0.25, 0.25, 0.4, 0.4, 0}}
        };
        QCOMPARE(Layout::stackingOrder(items, {}), (Layout::Order{a, b, c, d}));
        QCOMPARE(Layout::stackingOrder(items, {a, T{"missing", {}}, a}), (Layout::Order{b, c, d, a}));

        // No-op when already at front or back (even with empty stored order).
        QCOMPARE(Layout::reorder(items, {}, {d}, A::Front), Layout::Order{});
        QCOMPARE(Layout::reorder(items, {}, {a}, A::Back), Layout::Order{});
        QCOMPARE(Layout::reorder(items, {}, {b}, A::Forward), Layout::Order{});
        QCOMPARE(Layout::reorder(items, {}, {b}, A::Backward), Layout::Order{});
        QCOMPARE(Layout::reorder(items, {}, {}, A::Front), Layout::Order{});
        QCOMPARE(Layout::reorder(items, {}, {a, b, c, d}, A::Front), Layout::Order{});

        // Forward skips disjoint b and steps past nearest overlapping c.
        const auto fwd1 = Layout::reorder(items, {}, {a}, A::Forward);
        QCOMPARE(fwd1, (Layout::Order{b, c, a, d}));
        const auto fwd2 = Layout::reorder(items, fwd1, {a}, A::Forward);
        QCOMPARE(fwd2, (Layout::Order{b, c, d, a}));
        QCOMPARE(Layout::reorder(items, fwd2, {a}, A::Forward), fwd2);

        // Backward skips disjoint b when stepping d down past c, then past a.
        const auto bwd1 = Layout::reorder(items, fwd2, {a}, A::Backward);
        QCOMPARE(bwd1, (Layout::Order{b, c, a, d}));
        const auto bwd2 = Layout::reorder(items, bwd1, {a}, A::Backward);
        QCOMPARE(bwd2, (Layout::Order{b, a, c, d}));
        // Only disjoint b is below a, so another backward does nothing.
        QCOMPARE(Layout::reorder(items, bwd2, {a}, A::Backward), bwd2);

        // Front and Back move a single item to the extremes.
        QCOMPARE(Layout::reorder(items, {}, {a}, A::Front), (Layout::Order{b, c, d, a}));
        QCOMPARE(Layout::reorder(items, {}, {d}, A::Back), (Layout::Order{d, a, b, c}));

        // Group / multi-selection moves as a block and keeps member relative order.
        Layout::Items groupItems{
            {a, {0.1, 0.1, 0.3, 0.3, 0}},
            {b, {0.2, 0.2, 0.3, 0.3, 0}}, // overlaps a and c
            {c, {0.3, 0.3, 0.3, 0.3, 0}}, // overlaps b and d
            {d, {0.4, 0.4, 0.3, 0.3, 0}}, // overlaps c only
            {e, {0.8, 0.8, 0.1, 0.1, 0}}  // disjoint
        };
        // Non-contiguous selection {a, c} in [a, b, c, d, e]: b covers a, d covers c.
        const auto gFwd1 = Layout::reorder(groupItems, {}, {c, a}, A::Forward);
        QCOMPARE(gFwd1, (Layout::Order{b, a, c, d, e}));
        const auto gFwd2 = Layout::reorder(groupItems, gFwd1, {c, a}, A::Forward);
        QCOMPARE(gFwd2, (Layout::Order{b, d, a, c, e}));
        // Only disjoint e is above {a, c}, so Forward now does nothing.
        QCOMPARE(Layout::reorder(groupItems, gFwd2, {c, a}, A::Forward), gFwd2);
        // Backward steps {a, c} back behind d, then behind b.
        const auto gBwd1 = Layout::reorder(groupItems, gFwd2, {c, a}, A::Backward);
        QCOMPARE(gBwd1, (Layout::Order{b, a, c, d, e}));
        const auto gBwd2 = Layout::reorder(groupItems, gBwd1, {c, a}, A::Backward);
        QCOMPARE(gBwd2, (Layout::Order{a, c, b, d, e}));
        QCOMPARE(Layout::reorder(groupItems, gBwd2, {c, a}, A::Backward), gBwd2);
        // Front and Back preserve relative order [a, c].
        QCOMPARE(Layout::reorder(groupItems, {}, {c, a}, A::Front), (Layout::Order{b, d, e, a, c}));
        QCOMPARE(Layout::reorder(groupItems, {}, {c, a}, A::Back), (Layout::Order{a, c, b, d, e}));

        // Non-contiguous selection where intermediate item only overlaps the upper member (already above it):
        // Forward must skip x and step past y instead of performing an invisible step past x.
        Layout::Items skipItems{
            {a, {0.0, 0.0, 0.2, 0.2, 0}},
            {b, {0.5, 0.5, 0.2, 0.2, 0}}, // overlaps c (already above b), not a
            {c, {0.55, 0.55, 0.2, 0.2, 0}},
            {d, {0.6, 0.6, 0.2, 0.2, 0}}  // overlaps c
        };
        QCOMPARE(Layout::reorder(skipItems, {}, {a, c}, A::Forward), (Layout::Order{b, d, a, c}));

        // A step never moves a member the other way: c stays above d, which covers part of c.
        Layout::Items spreadItems{
            {a, {0.0, 0.0, 0.2, 0.2, 0}},
            {b, {0.1, 0.1, 0.2, 0.2, 0}}, // overlaps a
            {c, {0.6, 0.6, 0.2, 0.2, 0}}, // overlaps d
            {d, {0.7, 0.7, 0.2, 0.2, 0}}
        };
        QCOMPARE(Layout::reorder(spreadItems, {a, b, d, c}, {a, c}, A::Forward), (Layout::Order{b, d, a, c}));
        QCOMPARE(Layout::reorder(spreadItems, {a, d, b, c}, {a, c}, A::Backward), (Layout::Order{a, c, d, b}));

        // Rotated polygons govern overlap in Forward/Backward.
        Layout::Items rotated{
            {a, {0.1, 0.45, 0.6, 0.05, 45}},
            {b, {0.35, 0.2, 0.6, 0.05, 45}},  // AABB overlaps a, polygon does not
            {c, {0.1, 0.45, 0.6, 0.05, -45}}  // crosses a
        };
        QCOMPARE(Layout::reorder(rotated, {}, {a}, A::Forward), (Layout::Order{b, c, a}));

        // Stored non-visible targets (e.g. an empty zone) are preserved across reorders.
        Layout::Items zoneItems{
            {z1, {0.2, 0.2, 0.3, 0.3, 0}},
            {z2, {0.2, 0.2, 0.3, 0.3, 0}}
        };
        const T hiddenEmpty{"z", "empty"};
        QCOMPARE(Layout::reorder(zoneItems, {hiddenEmpty}, {z1}, A::Front),
                 (Layout::Order{z2, z1, hiddenEmpty}));
    }

    void unavailableTargetsKeepSlots()
    {
        const Layout::Target a{"a", {}}, b{"b", {}}, h{"h", {}}, z{"z", "empty"};
        Layout::Items items{{a, {}}, {b, {}}};
        const auto moved = Layout::reorder(items, {a, b, h}, {a}, Layout::OrderAction::Forward);
        items.insert(h, {});
        QCOMPARE(Layout::stackingOrder(items, moved), (Layout::Order{b, a, h}));
        QCOMPARE(Layout::reorder(items, {b, z, a}, {a}, Layout::OrderAction::Back),
                 (Layout::Order{a, h, z, b}));
    }

    void reorderBeyondLimit()
    {
        Layout::Items items;
        for (int i = 0; i <= Layout::MaxOrder; ++i) {
            items.insert({QString::number(i), {}}, {});
        }
        const auto ids = items.keys();
        const qsizetype middle = ids.size() / 2;
        using A = Layout::OrderAction;
        const QMap<A, qsizetype> destinations{{A::Front, ids.size() - 1}, {A::Forward, middle + 1},
                                             {A::Backward, middle - 1}, {A::Back, 0}};
        for (const auto &[action, to] : destinations.asKeyValueRange()) {
            auto expected = ids;
            expected.move(middle, to);
            const auto order = Layout::reorder(items, {}, {ids[middle]}, action);
            QVERIFY(order.size() <= Layout::MaxOrder);
            QCOMPARE(Layout::stackingOrder(items, order), expected);
        }
        // With two extra items a descending first pair cannot be encoded.
        items.insert({"z", {}}, {});
        QCOMPARE(Layout::reorder(items, {}, {ids[middle]}, A::Back), Layout::Order{});
    }

    void unpluggedAutomaticTargetDoesNotTakeClicks()
    {
        add(0);
        add(1);
        start();
        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        QQuickWindow window;
        window.resize(640, 400);
        LayoutEditor editor(window.contentItem());
        editor.setSize(window.size());
        editor.setClient(&client);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        client.startMonitoring(50);
        QTRY_COMPARE(client.layout().size(), 2);
        editor.setSelected("virtual:0");
        editor.bringToFront();
        QTRY_COMPARE(client.m_layoutPending, 0);
        const Layout::Order order{{"virtual:1", {}}, {"virtual:0", {}}};
        QCOMPARE(client.order(), order);
        editor.setSelected({});
        const auto before = client.layout().value("virtual:1");
        devices.removeEndpoint("virtual:0");
        QTRY_COMPARE(client.devices().size(), 1);
        QTRY_VERIFY(client.layout().value("virtual:1") != before);
        QCOMPARE(editor.selectionCount(), 0);
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, editor.canvasRect().center().toPoint());
        QCOMPARE(editor.selected(), QString("virtual:1"));
        QVERIFY(!client.layout().contains("virtual:0"));
        QCOMPARE(client.order(), order);
        add(0);
        QTRY_COMPARE(client.layout().size(), 2);
        QCOMPARE(client.order(), order);
    }

    void profileKeepsNewerSlots()
    {
        add(0);
        add(1);
        start();
        call("profile.save", {{"name", "Default"}});
        add(2);
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"], 3);
        const Layout::Target a{"virtual:0", {}}, b{"virtual:1", {}}, c{"virtual:2", {}};
        const Layout::Items items{{a, {}}, {b, {}}, {c, {}}};
        const auto setOrder = [&](const Layout::Order &order) {
            call("layout.restore", {{"devices", QJsonObject{}}, {"order", Layout::orderToJson(order)}});
        };
        const auto apply = [&](const Layout::Order &expected) {
            QCOMPARE(call("profile.apply", {{"name", "Default"}})["unsavedChanges"], false);
            Layout::Order order;
            const auto snapshot = call("layout.get", {{"includeOrder", true}});
            QVERIFY(Layout::orderFromJson(snapshot["order"], &order, [](const auto &) { return true; }));
            QCOMPARE(Layout::stackingOrder(items, order), expected);
        };
        // Neither b nor c has a saved name or placement yet.
        setOrder({a});
        QCOMPARE(call("status")["unsavedChanges"], true);
        apply({a, c, b});
        setOrder({c, a, b});
        QCOMPARE(call("status")["unsavedChanges"], false);
        apply({c, a, b});
        stop();
        start();
        QVERIFY(!QFileInfo::exists(config + "/layout.json.bad"));
        QCOMPARE(call("status")["unsavedChanges"], false);
    }

    void profileOrderLimit()
    {
        const Layout::Target a{"a", {}}, b{"b", {}};
        Layout::Items items{{a, {}}, {b, {}}};
        Layout::Order newer;
        QJsonObject names;
        for (int i = Layout::MaxOrder; i > 0; --i) {
            const auto id = QString("n%1").arg(i, 4, 10, QChar('0'));
            names.insert(id, id);
            newer.append({id, {}});
            items.insert({id, {}}, {});
        }
        const auto restore = [&](const Layout::Order &saved, const Layout::Order &expected) {
            const QJsonObject profile{{"knownDevices", QJsonArray{"a", "b"}},
                {"layout", QJsonObject{{"names", QJsonObject{{"a", "a"}, {"b", "b"}}},
                                       {"order", Layout::orderToJson(saved)}}}};
            QJsonObject layout{{"names", names}, {"order", Layout::orderToJson(newer)}};
            QJsonObject output;
            Profiles::restore(profile, &output, &layout, {});
            Layout parsed;
            QVERIFY(parsed.loadOrder(layout));
            QCOMPARE(Layout::stackingOrder(items, parsed.order), expected);
            QVERIFY(Profiles::matches(profile, output, layout));
        };
        restore({a, b}, Layout::Order{a, b} + newer);
        // Reversing the first pair leaves no long enough implicit prefix.
        // The saved order takes priority over the two oldest stack entries.
        restore({b, a}, Layout::Order{newer[1], newer[0]} + newer.mid(2) + Layout::Order{b, a});
    }

    void jsonValidation()
    {
        using T = Layout::Target;
        const T a{"dev0", {}}, z{"dev1", "ch1"};
        const auto encoded = Layout::orderToJson({a, z});
        QCOMPARE(encoded.size(), 2);
        QCOMPARE(encoded[0].toObject(), (QJsonObject{{"id", "dev0"}}));
        QCOMPARE(encoded[1].toObject(), (QJsonObject{{"id", "dev1"}, {"zone", "ch1"}}));

        Layout::Order parsed;
        const auto allKnown = [](const T &) { return true; };
        QVERIFY(Layout::orderFromJson(QJsonValue::Undefined, &parsed, allKnown));
        QVERIFY(parsed.isEmpty());
        QVERIFY(Layout::orderFromJson(QJsonArray{}, &parsed, allKnown));
        QVERIFY(parsed.isEmpty());
        QVERIFY(Layout::orderFromJson(encoded, &parsed, allKnown));
        QCOMPARE(parsed, (Layout::Order{a, z}));

        QVERIFY(!Layout::orderFromJson(QJsonValue::Null, &parsed, allKnown));
        QVERIFY(!Layout::orderFromJson(QJsonObject{}, &parsed, allKnown));
        QVERIFY(!Layout::orderFromJson(false, &parsed, allKnown));

        // Keeps valid unique entries and returns false when any entry is invalid, duplicate, or unknown.
        const QJsonArray mixed{
            QJsonObject{{"id", "dev0"}},
            QJsonObject{{"id", "dev0"}},
            QJsonObject{{"id", "dev0"}, {"extra", 1}},
            QJsonObject{{"id", "dev1"}, {"zone", ""}},
            QJsonObject{{"id", ""}},
            QJsonObject{{"id", "unknown"}},
            QJsonObject{{"id", "dev1"}, {"zone", "ch1"}},
            42
        };
        QVERIFY(!Layout::orderFromJson(mixed, &parsed, [&](const T &t) { return t == a || t == z; }));
        QCOMPARE(parsed, (Layout::Order{a, z}));

        // Enforces MaxOrder bound.
        QJsonArray oversized;
        for (int i = 0; i < Layout::MaxOrder + 5; ++i) {
            oversized.append(QJsonObject{{"id", QString("d%1").arg(i)}});
        }
        QVERIFY(!Layout::orderFromJson(oversized, &parsed, allKnown));
        QCOMPARE(parsed.size(), Layout::MaxOrder);
    }

    void daemonPersistenceAndProfiles()
    {
        add(0);
        add(1);
        add(2);

        // Legacy layout.json without "order" loads without warnings or .bad backup.
        const QString layoutFile = config + "/layout.json";
        write(layoutFile, QJsonDocument(QJsonObject{
            {"version", 1},
            {"placements", QJsonObject{
                {"virtual:0", Layout::json({0.2, 0.2, 0.5, 0.5, 0})},
                {"virtual:1", Layout::json({0.2, 0.2, 0.5, 0.5, 0})}
            }},
            {"names", QJsonObject{
                {"virtual:0", "Omaneon Virtual Strip"},
                {"virtual:1", "Omaneon Virtual Strip"}
            }}
        }).toJson());
        start();
        QVERIFY(!QFileInfo::exists(layoutFile + ".bad"));
        const auto snapshot = [&] {
            return call("layout.get", {{"includeZones", true}, {"includeGroups", true}, {"includeOrder", true}});
        };
        QCOMPARE(snapshot()["order"].toArray(), QJsonArray{});
        call("layout.get", {{"includeOrder", "yes"}}, "invalid_params");
        QVERIFY(!call("layout.get").contains("order"));

        // Reordering never changes sampled LED colors.
        call("effect.set", {{"id", "gradient"}, {"parameters", QJsonObject{{"angle", 0}, {"speed", 0}}}});
        QTest::qWait(80);
        const auto framesBefore = daemon->m_lastFrames;
        const auto order0 = Layout::orderToJson({{"virtual:1", {}}, {"virtual:2", {}}, {"virtual:0", {}}});
        call("layout.restore", {{"devices", QJsonObject{}}, {"order", order0}});
        QCOMPARE(snapshot()["order"].toArray(), order0);
        QTest::qWait(80);
        QCOMPARE(daemon->m_lastFrames, framesBefore);

        // Atomic validation rejects bad order without changing state or devices.
        const auto beforeBad = snapshot();
        const QJsonObject devEdit{{"virtual:0", QJsonObject{
            {"placement", Layout::json({0.1, 0.1, 0.2, 0.2, 90})}, {"zones", QJsonValue::Null}}}};
        for (const auto &bad : QList<QJsonValue>{
                 false, QJsonValue::Null, QJsonObject{},
                 QJsonArray{QJsonObject{{"id", "virtual:0"}}, QJsonObject{{"id", "virtual:0"}}},
                 QJsonArray{QJsonObject{{"id", "missing"}}},
                 QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", "left"}}},
                 QJsonArray{QJsonObject{{"id", "virtual:0"}, {"extra", true}}}}) {
            call("layout.restore", {{"devices", devEdit}, {"order", bad}}, "invalid_params");
            QCOMPARE(snapshot(), beforeBad);
        }

        // Order survives daemon restart and unplugging an automatic device.
        stop();
        devices.removeEndpoint("virtual:2");
        start();
        QCOMPARE(snapshot()["order"].toArray(), order0);
        QVERIFY(!snapshot()["devices"].toObject().contains("virtual:2"));
        call("layout.set", {{"id", "virtual:2"}, {"placement", Layout::json({0.3, 0.3, 0.3, 0.3, 15})}});
        QCOMPARE(snapshot()["order"].toArray(), order0);

        // Splitting removes whole-device entry; rejoining and resetting a connected split device remove zone entries.
        call("layout.split", {{"id", "virtual:0"}});
        QCOMPARE(snapshot()["order"].toArray(),
                 Layout::orderToJson({{"virtual:1", {}}, {"virtual:2", {}}}));
        const auto splitOrder = Layout::orderToJson({
            {"virtual:0", "right"}, {"virtual:1", {}}, {"virtual:0", "left"}, {"virtual:2", {}}
        });
        call("layout.restore", {{"devices", QJsonObject{}}, {"order", splitOrder}});
        QCOMPARE(snapshot()["order"].toArray(), splitOrder);
        // Resetting a single zone keeps its order entry.
        call("layout.reset", {{"id", "virtual:0"}, {"zone", "left"}});
        QCOMPARE(snapshot()["order"].toArray(), splitOrder);
        // Rejoining drops stale zone entries.
        call("layout.rejoin", {{"id", "virtual:0"}});
        QCOMPARE(snapshot()["order"].toArray(),
                 Layout::orderToJson({{"virtual:1", {}}, {"virtual:2", {}}}));
        // Resetting a connected split device rejoins it and drops stale zone entries.
        call("layout.split", {{"id", "virtual:0"}});
        call("layout.restore", {{"devices", QJsonObject{}}, {"order", splitOrder}});
        call("layout.reset", {{"id", "virtual:0"}});
        QCOMPARE(snapshot()["order"].toArray(),
                 Layout::orderToJson({{"virtual:1", {}}, {"virtual:2", {}}}));

        // Profiles: save, unsavedChanges, legacy profile without order, apply preserving newer devices.
        call("layout.restore", {{"devices", QJsonObject{}}, {"order", QJsonArray{}}});
        const auto legacyId = call("profile.save", {{"name", "Legacy"}})["activeProfile"].toObject()["id"].toString();
        const auto legacyPath = config + "/profiles/" + legacyId + ".json";
        QVERIFY(!read(legacyPath).contains("\"order\""));

        const auto ordered = Layout::orderToJson({{"virtual:1", {}}, {"virtual:0", {}}});
        call("layout.restore", {{"devices", QJsonObject{}}, {"order", ordered}});
        QCOMPARE(call("status")["unsavedChanges"], true);
        const auto orderedId = call("profile.save", {{"name", "Ordered"}})["activeProfile"].toObject()["id"].toString();
        QCOMPARE(call("status")["unsavedChanges"], false);
        const auto swapped = Layout::orderToJson({{"virtual:0", {}}, {"virtual:1", {}}});
        call("layout.restore", {{"devices", QJsonObject{}}, {"order", swapped}});
        QCOMPARE(call("status")["unsavedChanges"], true);
        call("layout.restore", {{"devices", QJsonObject{}}, {"order", ordered}});
        QCOMPARE(call("status")["unsavedChanges"], false);

        // Plug in a newer device unknown to both profiles and put it in order.
        add(3);
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"], 3);
        const auto withNewer = Layout::orderToJson({{"virtual:0", {}}, {"virtual:3", {}}, {"virtual:1", {}}});
        call("layout.restore", {{"devices", QJsonObject{}}, {"order", withNewer}});
        call("profile.apply", {{"name", "Legacy"}});
        QCOMPARE(snapshot()["order"].toArray(), Layout::orderToJson({
            {"virtual:0", {}}, {"virtual:1", {}}, {"virtual:3", {}}, {"virtual:2", {}}}));
        QCOMPARE(call("status")["unsavedChanges"], false);
        call("profile.apply", {{"name", "Ordered"}});
        QCOMPARE(snapshot()["order"].toArray(),
                 Layout::orderToJson({{"virtual:2", {}}, {"virtual:1", {}}, {"virtual:3", {}}, {"virtual:0", {}}}));
        QCOMPARE(call("status")["unsavedChanges"], false);

        // Corrupt order in layout.json keeps valid entries and writes .bad backup;
        // corrupt order in profile ignores the profile and writes .bad backup.
        const auto expectedAfterRecovery = snapshot()["order"].toArray();
        stop();
        {
            auto doc = QJsonDocument::fromJson(read(layoutFile)).object();
            auto badOrder = doc["order"].toArray();
            badOrder.append(QJsonObject{{"id", "nonexistent"}});
            badOrder.append(QJsonObject{{"id", "virtual:0"}}); // duplicate
            doc.insert("order", badOrder);
            write(layoutFile, QJsonDocument(doc).toJson());
        }
        const auto orderedPath = config + "/profiles/" + orderedId + ".json";
        {
            auto doc = QJsonDocument::fromJson(read(orderedPath)).object();
            auto layout = doc["layout"].toObject();
            layout.insert("order", QJsonArray{QJsonObject{{"id", "virtual:0"}}, QJsonObject{{"id", "virtual:0"}}});
            doc.insert("layout", layout);
            write(orderedPath, QJsonDocument(doc).toJson());
        }
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Invalid saved stacking order.*"));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Ignoring invalid profile .*"));
        start();
        QCOMPARE(snapshot()["order"].toArray(), expectedAfterRecovery);
        QVERIFY(QFileInfo::exists(layoutFile + ".bad"));
        QVERIFY(QFileInfo::exists(orderedPath + ".bad"));
        call("profile.apply", {{"name", "Ordered"}}, "profile_not_found");
    }

    // Every reorder sends all visible items, so one missing zone must not block the others.
    void unavailableZonesKeepOrdering_data()
    {
        QTest::addColumn<QByteArray>("from");
        QTest::addColumn<QByteArray>("to");
        QTest::newRow("renamed zone") << QByteArray("id: \"left\"") << QByteArray("id: \"renamed\"");
        QTest::newRow("no zones") << QByteArray("return zones;") << QByteArray("return [];");
        QTest::newRow("failed device") << QByteArray("export function Initialize() {")
                                      << QByteArray("export function Initialize() { throw new Error(\"gone\");");
    }

    void unavailableZonesKeepOrdering()
    {
        QFETCH(QByteArray, from);
        QFETCH(QByteArray, to);
        const auto pluginFile = root.filePath("plugins/virtual.js");
        const auto original = read(pluginFile);
        const auto restore = qScopeGuard([&] { write(pluginFile, original); });
        add(0);
        start();
        call("layout.split", {{"id", "virtual:0"}});
        const Layout::Target left{"virtual:0", "left"}, right{"virtual:0", "right"};
        stop();
        auto changed = original;
        changed.replace(from, to);
        QVERIFY(changed != original);
        write(pluginFile, changed);
        daemon = std::make_unique<Daemon>(root.filePath("omaneon/daemon.sock"), &devices,
                                          QStringList{root.filePath("plugins")});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        socket.connectToServer(root.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["starting"].toInt(), 0);
        const auto stored = [&] { return call("layout.get", {{"includeOrder", true}})["order"].toArray(); };
        for (const auto &order : {Layout::Order{left, right}, Layout::Order{right, left}}) {
            call("layout.restore", {{"devices", QJsonObject{}}, {"order", Layout::orderToJson(order)}});
            QCOMPARE(stored(), Layout::orderToJson(order));
        }
        call("layout.restore", {{"devices", QJsonObject{}},
            {"order", Layout::orderToJson({{"virtual:0", "missing"}})}}, "invalid_params");
        stop();
        write(pluginFile, original);
        start();
        QCOMPARE(stored(), Layout::orderToJson({right, left}));
        QVERIFY(!QFileInfo::exists(config + "/layout.json.bad"));
    }

    void windowAndEditor()
    {
        add(0);
        add(1);
        add(2);
        start();
        call("effect.set", {{"id", "gradient"}});
        const Placement same{0.2, 0.2, 0.6, 0.6, 0};
        for (const auto *id : {"virtual:0", "virtual:1", "virtual:2"}) {
            call("layout.set", {{"id", id}, {"placement", Layout::json(same)}});
        }
        QVERIFY(QDir(config).mkdir("theme"));
        write(config + "/theme/colors.toml",
              "mode = \"dark\"\naccent = \"#7aa2f7\"\nbackground = \"#1a1b26\"\n"
              "lighter_background = \"#24283b\"\nforeground = \"#a9b1d6\"\n");
        Theme theme(config, nullptr, "/nonexistent/hyprctl");
        Translator translator(config + "/language", ":/i18n");
        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        client.startMonitoring(50);

        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1100, 720);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto *editor = window->findChild<LayoutEditor *>("layoutEditor");
        QVERIFY(editor);
        std::function<QQuickItem *(QQuickItem *, const QString &)> find =
            [&](QQuickItem *item, const QString &name) -> QQuickItem * {
            if (item->objectName() == name) {
                return item;
            }
            for (auto *child : item->childItems()) {
                if (auto *found = find(child, name)) {
                    return found;
                }
            }
            return nullptr;
        };
        const auto item = [&](const QString &name) { return find(window->contentItem(), name); };
        const auto point = [&](double x, double y) {
            return editor->mapToScene(QPointF(x * editor->width(), y * editor->height())).toPoint();
        };
        const auto clickCanvas = [&](double x, double y, Qt::KeyboardModifiers mods = {}) {
            QTest::mouseClick(window, Qt::LeftButton, mods, point(x, y));
        };
        const auto clickButton = [&](const QString &name) {
            auto *button = item(name);
            QVERIFY2(button && button->isVisible() && button->isEnabled(), qPrintable(name));
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                              button->mapToScene(button->boundingRect().center()).toPoint());
        };
        const auto key = [&](Qt::Key k, Qt::KeyboardModifiers mods = {}) {
            editor->forceActiveFocus();
            QTest::keyClick(window, k, mods);
        };
        const auto daemonOrder = [&] {
            return call("layout.get", {{"includeOrder", true}})["order"].toArray();
        };
        const auto expectOneStep = [&](const std::function<void()> &run, const QJsonArray &expected) {
            QTRY_COMPARE(client.m_layoutPending, 0);
            const auto before = daemonOrder();
            const auto undoCount = client.m_undo.size();
            run();
            QTRY_COMPARE(client.m_layoutPending, 0);
            QCOMPARE(client.m_undo.size(), undoCount + 1);
            QCOMPARE(daemonOrder(), expected);
            key(Qt::Key_Z, Qt::ControlModifier);
            QTRY_COMPARE(client.m_layoutPending, 0);
            QCOMPARE(daemonOrder(), before);
            key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
            QTRY_COMPARE(client.m_layoutPending, 0);
            QCOMPARE(daemonOrder(), expected);
            QCOMPARE(client.m_undo.size(), undoCount + 1);
        };
        const auto expectNoOp = [&](const std::function<void()> &run) {
            QTRY_COMPARE(client.m_layoutPending, 0);
            const auto before = daemonOrder();
            const auto undoCount = client.m_undo.size();
            const auto revision = client.m_layoutRevision;
            run();
            QCOMPARE(client.m_layoutPending, 0);
            QCOMPARE(client.m_undo.size(), undoCount);
            QCOMPARE(client.m_layoutRevision, revision);
            QCOMPARE(daemonOrder(), before);
        };

        QTRY_VERIFY(!client.previewImage().isNull() && client.devices().size() == 3
                    && client.layout().size() == 3);
        QTRY_VERIFY(editor->width() > 100 && editor->height() > 100);

        // Default order is [virtual:0, virtual:1, virtual:2]: first click selects topmost (virtual:2).
        clickCanvas(0.5, 0.5);
        QCOMPARE(editor->selected(), QString("virtual:2"));
        // Already at front: Bring to front and Bring forward are disabled and no-op.
        QVERIFY(!editor->canBringToFront() && !editor->canBringForward());
        QVERIFY(editor->canSendBackward() && editor->canSendToBack());
        expectNoOp([&] { key(Qt::Key_BracketRight, Qt::ControlModifier); });
        expectNoOp([&] { key(Qt::Key_BracketRight, Qt::ControlModifier | Qt::ShiftModifier); });
        expectNoOp([&] { key(Qt::Key_BraceRight, Qt::ControlModifier | Qt::ShiftModifier); });

        // Send backward via mouse button, then Send to back via Ctrl+Shift+[ (Key_BraceLeft).
        expectOneStep([&] { clickButton("sendBackwardButton"); },
                      Layout::orderToJson({{"virtual:0", {}}, {"virtual:2", {}}, {"virtual:1", {}}}));
        QVERIFY(editor->canBringToFront() && editor->canBringForward()
                && editor->canSendBackward() && editor->canSendToBack());

        // Optional screenshot capture of the inspector with all four buttons enabled at 1100x720 and 640x460.
        const QString shotDir = qEnvironmentVariable("OMANEON_ORDER_SHOT_DIR");
        if (!shotDir.isEmpty()) {
            QVERIFY(QDir().mkpath(shotDir));
            QTest::mouseMove(window, {1, 1});
            QTest::qWait(150);
            QVERIFY(window->grabWindow().save(shotDir + "/inspector-order-1100x720.png"));
            window->resize(640, 460);
            window->setProperty("compactTab", "inspector");
            QTest::qWait(150);
            if (auto *scroll = item("inspectorScroll")) {
                if (auto *flickable = scroll->property("contentItem").value<QQuickItem *>()) {
                    flickable->setProperty("contentY", 220.0);
                }
            }
            QTest::qWait(100);
            QVERIFY(window->grabWindow().save(shotDir + "/inspector-order-640x460.png"));
            window->resize(1100, 720);
            QTest::qWait(120);
        }

        expectOneStep([&] { key(Qt::Key_BraceLeft, Qt::ControlModifier | Qt::ShiftModifier); },
                      Layout::orderToJson({{"virtual:2", {}}, {"virtual:0", {}}, {"virtual:1", {}}}));
        QVERIFY(!editor->canSendBackward() && !editor->canSendToBack());
        expectNoOp([&] { key(Qt::Key_BracketLeft, Qt::ControlModifier); });
        expectNoOp([&] { key(Qt::Key_BracketLeft, Qt::ControlModifier | Qt::ShiftModifier); });

        // Verify hit order follows new stacking order [virtual:2, virtual:0, virtual:1]:
        // deselect, then clicking selects virtual:1 -> virtual:0 -> virtual:2.
        key(Qt::Key_Escape);
        QCOMPARE(editor->selectionCount(), 0);
        clickCanvas(0.5, 0.5);
        QCOMPARE(editor->selected(), QString("virtual:1"));
        clickCanvas(0.5, 0.5);
        QCOMPARE(editor->selected(), QString("virtual:0"));
        clickCanvas(0.5, 0.5);
        QCOMPARE(editor->selected(), QString("virtual:2"));

        // Plain [ and ] still rotate.
        const double rotationBefore = editor->placement()["rotation"].toDouble();
        key(Qt::Key_BracketRight);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->placement()["rotation"].toDouble(), std::fmod(rotationBefore + 15.0, 360.0));
        key(Qt::Key_BracketLeft);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->placement()["rotation"].toDouble(), rotationBefore);

        // Bring forward via Ctrl+] and Bring to front via Ctrl+Shift+] (Key_BraceRight).
        expectOneStep([&] { key(Qt::Key_BracketRight, Qt::ControlModifier); },
                      Layout::orderToJson({{"virtual:0", {}}, {"virtual:2", {}}, {"virtual:1", {}}}));
        expectOneStep([&] { key(Qt::Key_BraceRight, Qt::ControlModifier | Qt::ShiftModifier); },
                      Layout::orderToJson({{"virtual:0", {}}, {"virtual:1", {}}, {"virtual:2", {}}}));

        // Send to back via mouse button, Bring to front via mouse button, Bring forward via mouse button.
        expectOneStep([&] { clickButton("sendToBackButton"); },
                      Layout::orderToJson({{"virtual:2", {}}, {"virtual:0", {}}, {"virtual:1", {}}}));
        expectOneStep([&] { clickButton("bringForwardButton"); },
                      Layout::orderToJson({{"virtual:0", {}}, {"virtual:2", {}}, {"virtual:1", {}}}));
        expectOneStep([&] { clickButton("bringToFrontButton"); },
                      Layout::orderToJson({{"virtual:0", {}}, {"virtual:1", {}}, {"virtual:2", {}}}));

        // Multi-selection: select virtual:0 and virtual:2 (order is [0, 1, 2]).
        // Grouping and ungrouping do not change order.
        editor->select("virtual:0", {});
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          item("lightsDevice-virtual:0")->mapToScene(
                              item("lightsDevice-virtual:0")->boundingRect().center()).toPoint());
        QTest::mouseClick(window, Qt::LeftButton, Qt::ShiftModifier,
                          item("lightsDevice-virtual:2")->mapToScene(
                              item("lightsDevice-virtual:2")->boundingRect().center()).toPoint());
        QCOMPARE(editor->selectionCount(), 2);
        QVERIFY(item("inspectorOrderSection")->isVisible());
        // Multi-selection Send to back moves {0, 2} as a block preserving [0, 2].
        expectOneStep([&] { key(Qt::Key_BracketLeft, Qt::ControlModifier | Qt::ShiftModifier); },
                      Layout::orderToJson({{"virtual:0", {}}, {"virtual:2", {}}, {"virtual:1", {}}}));
        // Multi-selection Bring forward steps {0, 2} past virtual:1.
        expectOneStep([&] { key(Qt::Key_BracketRight, Qt::ControlModifier); },
                      Layout::orderToJson({{"virtual:1", {}}, {"virtual:0", {}}, {"virtual:2", {}}}));
        // Multi-selection Send backward steps {0, 2} back behind virtual:1.
        expectOneStep([&] { key(Qt::Key_BracketLeft, Qt::ControlModifier); },
                      Layout::orderToJson({{"virtual:0", {}}, {"virtual:2", {}}, {"virtual:1", {}}}));
        // Multi-selection Bring to front moves {0, 2} to front preserving [0, 2].
        expectOneStep([&] { key(Qt::Key_BracketRight, Qt::ControlModifier | Qt::ShiftModifier); },
                      Layout::orderToJson({{"virtual:1", {}}, {"virtual:0", {}}, {"virtual:2", {}}}));

        // Group {0, 2}: grouping and ungrouping keep the exact order.
        const auto orderBeforeGroup = daemonOrder();
        key(Qt::Key_G, Qt::ControlModifier);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->groupName(), QString("Group 1"));
        QCOMPARE(daemonOrder(), orderBeforeGroup);
        expectOneStep([&] { clickButton("sendToBackButton"); },
                      Layout::orderToJson({{"virtual:0", {}}, {"virtual:2", {}}, {"virtual:1", {}}}));
        expectOneStep([&] { clickButton("bringToFrontButton"); },
                      Layout::orderToJson({{"virtual:1", {}}, {"virtual:0", {}}, {"virtual:2", {}}}));
        const auto orderBeforeUngroup = daemonOrder();
        key(Qt::Key_G, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(editor->groupName().isEmpty());
        QCOMPARE(daemonOrder(), orderBeforeUngroup);

        // Zones: split virtual:0, order a zone, verify split/rejoin removes stale entries and undo restores them.
        editor->setSelected("virtual:0");
        QCOMPARE(editor->selectionCount(), 1);
        const auto orderBeforeSplit = daemonOrder();
        key(Qt::Key_S);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(editor->split());
        // Split parent device is not on the canvas, so order section is hidden.
        QVERIFY(!item("inspectorOrderSection")->isVisible());
        QCOMPARE(daemonOrder(), Layout::orderToJson({{"virtual:1", {}}, {"virtual:2", {}}}));
        // Undo split restores virtual:0 in order atomically!
        key(Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(!editor->split());
        QCOMPARE(daemonOrder(), orderBeforeSplit);
        // Redo split, select zone left, bring it to front and send it backward.
        key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(editor->split());
        editor->select("virtual:0", "left");
        QCOMPARE(editor->selectedZone(), QString("left"));
        QVERIFY(item("inspectorOrderSection")->isVisible());
        expectOneStep([&] { clickButton("bringToFrontButton"); },
                      Layout::orderToJson({{"virtual:0", "right"}, {"virtual:1", {}},
                                           {"virtual:2", {}}, {"virtual:0", "left"}}));
        expectOneStep([&] { key(Qt::Key_BracketLeft, Qt::ControlModifier); },
                      Layout::orderToJson({{"virtual:0", "right"}, {"virtual:1", {}},
                                           {"virtual:0", "left"}, {"virtual:2", {}}}));

        // Verify selected item is still painted on top while selected even when behind in stacking order.
        // Place virtual:0/left at back, select it, and confirm its accent outline appears on the shared edge.
        clickButton("sendToBackButton");
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonOrder().first().toObject(), (QJsonObject{{"id", "virtual:0"}, {"zone", "left"}}));
        QTest::qWait(80);
        {
            const QImage frame = window->grabWindow();
            const QPoint edge = point(0.35, 0.2);
            bool sawAccent = false;
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    const QColor px = frame.pixelColor(edge.x() + dx, edge.y() + dy);
                    if (px.blue() > px.red() + 40 && px.blue() > 160) {
                        sawAccent = true;
                    }
                }
            }
            QVERIFY2(sawAccent, "Expected selected item's accent outline painted on top");
        }
        // Click on the shared area of virtual:0/left while it is selected: stays selected, next click cycles.
        clickCanvas(0.35, 0.5);
        QCOMPARE(editor->selected(), QString("virtual:0"));
        QCOMPARE(editor->selectedZone(), QString("left"));
        clickCanvas(0.35, 0.5);
        QVERIFY(editor->selected() != QString("virtual:0") || editor->selectedZone() != QString("left"));

        QVERIFY(warnings.isEmpty());
    }
};

int runOrderTests(int argc, char **argv)
{
    OrderTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "order_tests.moc"
