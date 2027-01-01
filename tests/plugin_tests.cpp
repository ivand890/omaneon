#include "pluginhost.h"
#include "virtualtransport.h"
#include <QElapsedTimer>
#include <QFile>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>
#include <mutex>

class PluginTests : public QObject
{
    Q_OBJECT
private:
    QTemporaryDir dir;
    int serial = 0;

    QString plugin(const QString &extra = {}, const QString &replace = {}, const QString &with = {})
    {
        QString source = QStringLiteral(R"JS(
export function Name() { return 'Test'; }
export function Type() { return 'virtual'; }
export function Size() { return [2, 1]; }
export function LedNames() { return ['A', 'B']; }
export function LedPositions() { return [[0,0], [1,0]]; }
export function Initialize() { }
export function Render() { }
export function Shutdown(suspending) { }
)JS");
        if (!replace.isEmpty()) {
            source.replace(replace, with);
        }
        source += extra;
        QString path = dir.filePath(QString::number(++serial) + ".js");
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(source.toUtf8()) < 0) {
            return {};
        }
        return path;
    }

private slots:
    void refreshIntervalMetadata_data()
    {
        QTest::addColumn<QString>("extra");
        QTest::addColumn<int>("interval");
        QTest::newRow("absent") << QString() << 0;
        QTest::newRow("minimum") << QString("export function RefreshInterval() { return 100; }") << 100;
        QTest::newRow("maximum") << QString("export function RefreshInterval() { return 60000; }") << 60000;
        for (const auto &value : {"99", "60001", "0", "-100", "100.5", "NaN", "Infinity",
                                  "'100'", "true", "null", "undefined", "[]", "({})"}) {
            QTest::newRow(value) << QString("export function RefreshInterval() { return %1; }").arg(value)
                                << -1;
        }
        QTest::newRow("not-function") << QString("export const RefreshInterval = 100;") << -1;
        QTest::newRow("throw-error")
            << QString("export function RefreshInterval() { throw new Error('bad interval'); }") << -1;
        QTest::newRow("throw-primitive")
            << QString("export function RefreshInterval() { throw 100; }") << -1;
    }

    void refreshIntervalMetadata()
    {
        QFETCH(QString, extra);
        QFETCH(int, interval);
        const QString path = plugin(extra);
        PluginHost host;
        QCOMPARE(host.load(path), interval >= 0);
        PluginMetadata metadata;
        QString error;
        QCOMPARE(PluginHost::probe(path, &metadata, &error), interval >= 0);
        if (interval >= 0) {
            QCOMPARE(host.metadata().refreshIntervalMs, interval);
            QCOMPARE(metadata.refreshIntervalMs, interval);
        } else {
            QVERIFY(host.failed());
            QVERIFY2(host.error().contains("RefreshInterval"), qPrintable(host.error()));
            QVERIFY2(error.contains("RefreshInterval"), qPrintable(error));
        }
    }

    void refreshIntervalReadOnce()
    {
        PluginHost host;
        QVERIFY(host.load(plugin("let reads = 0; export function RefreshInterval() { "
                                 "if (++reads !== 1) throw new Error('read twice'); return 100; }")));
        QVERIFY(host.initialize());
        for (int i = 0; i < 3; ++i) {
            QVERIFY(host.renderFrame({qRgb(1, 2, 3), qRgb(4, 5, 6)}));
            QCOMPARE(host.metadata().refreshIntervalMs, 100);
        }
        QVERIFY(host.shutdown(false));
    }

    void virtualPlugin()
    {
        VirtualTransport transport;
        PluginHost host(&transport);
        QVERIFY2(host.load(QFINDTESTDATA("../plugins/virtual.js")), qPrintable(host.error()));
        QCOMPARE(host.metadata().name, QString("Omaneon Virtual Strip"));
        QCOMPARE(host.metadata().publisher, QString("Omaneon"));
        QCOMPARE(host.metadata().type, QString("virtual"));
        QCOMPARE(host.metadata().size, QSize(4, 1));
        QCOMPARE(host.metadata().parameters.size(), 2);
        QCOMPARE(host.metadata().zones.size(), 2);
        QCOMPARE(host.metadata().zones[0].id, QString("left"));
        QCOMPARE(host.metadata().zones[0].name, QString("Left"));
        QCOMPARE(host.metadata().zones[0].size, QSize(2, 1));
        QCOMPARE(host.metadata().zones[0].leds, QList<int>({0, 1}));
        QCOMPARE(host.metadata().zones[1].id, QString("right"));
        QCOMPARE(host.metadata().zones[1].leds, QList<int>({2, 3}));
        QVERIFY(host.initialize());
        QVERIFY2(host.render({{1,2,3}, {4,5,6}, {7,8,9}, {10,11,12}}), qPrintable(host.error()));
        QCOMPARE(transport.packets.last().bytes, QByteArray::fromHex("a50102030405060708090a0b0c"));
        QVERIFY(host.setProperty("enabled", false));
        QVERIFY2(host.render({{1,2,3}, {4,5,6}, {7,8,9}, {10,11,12}}), qPrintable(host.error()));
        QCOMPARE(transport.packets.last().bytes, QByteArray::fromHex("a5000000000000000000000000"));
        QVERIFY(host.setProperty("ledCount", 2));
        QVERIFY2(host.render({{1,2,3}, {4,5,6}, {7,8,9}, {10,11,12}}), qPrintable(host.error()));
        QCOMPARE(host.metadata().ledNames.size(), 2);
        QCOMPARE(host.metadata().size, QSize(2, 1));
        QCOMPARE(host.metadata().zones[0].leds, QList<int>({0}));
        QCOMPARE(host.metadata().zones[1].leds, QList<int>({1}));
        QVERIFY(host.setProperty("ledCount", 1));
        QVERIFY2(host.render({{1,2,3}, {4,5,6}}), qPrintable(host.error()));
        QVERIFY(host.metadata().zones[0].leds.isEmpty());
        QCOMPARE(host.metadata().zones[0].size, QSize(1, 1));
        QCOMPARE(host.metadata().zones[1].leds, QList<int>({0}));
        QVERIFY(host.render({{1,2,3}}));
        QVERIFY(host.shutdown(false));
        QVERIFY(!host.render({{1,2,3}}));
    }

    void zonesMetadata_data()
    {
        QTest::addColumn<QString>("replace");
        QTest::addColumn<QString>("with");
        QTest::addColumn<QString>("extra");
        QTest::addColumn<bool>("accepted");
        QTest::addColumn<QString>("error");
        auto row = [](const char *name, QString replace, QString with, QString extra,
                      bool accepted, QString error = {}) {
            QTest::newRow(name) << replace << with << extra << accepted << error;
        };
        row("absent", {}, {}, {}, true);
        row("empty-array", {}, {}, "export function Zones() { return []; }", true);
        row("two-zones", {}, {}, R"JS(
export function Zones() {
    return [
        {id: 'ch1', name: 'Channel 1', size: [1, 1], leds: [0], positions: [[0, 0]]},
        {id: 'ch2', name: 'Channel 2', size: [1, 1], leds: [1], positions: [[0, 0]]}
    ];
}
)JS", true);
        row("empty-zone-included", {}, {}, R"JS(
export function Zones() {
    return [
        {id: 'ch1', name: 'Channel 1', size: [2, 1], leds: [0, 1], positions: [[0, 0], [1, 0]]},
        {id: 'ch2', name: 'Channel 2', size: [1, 1], leds: [], positions: []}
    ];
}
)JS", true);
        row("all-empty-zones",
            "export function LedNames() { return ['A', 'B']; }\n"
            "export function LedPositions() { return [[0,0], [1,0]]; }",
            "export function LedNames() { return []; }\n"
            "export function LedPositions() { return []; }",
            R"JS(
export function Zones() {
    return [
        {id: 'ch1', name: 'Channel 1', size: [1, 1], leds: [], positions: []},
        {id: 'ch2', name: 'Channel 2', size: [1, 1], leds: [], positions: []}
    ];
}
)JS", true);
        row("swapped-positions", {}, {},
            "export function Zones() { return [{id:'a',name:'A',size:[2,1],leds:[0,1],positions:[[1,0],[0,0]]}]; }",
            false, "part of the device grid");
        row("zone-larger-than-device", {}, {},
            "export function Zones() { return [{id:'a',name:'A',size:[8,1],leds:[0,1],positions:[[0,0],[1,0]]}]; }",
            false, "part of the device grid");
        row("not-callable", {}, {}, "export const Zones = [];", false, "Zones");
        row("non-array", {}, {}, "export function Zones() { return {}; }", false, "Zones");
        row("too-many-zones", {}, {},
            "export function Zones() { return Array(257).fill({}); }", false, "256");
        row("throws-error", {}, {},
            "export function Zones() { throw new Error('zone boom'); }", false, "zone boom");
        row("throws-primitive", {}, {},
            "export function Zones() { throw 'zone primitive'; }", false, "zone primitive");
        row("element-null", {}, {}, "export function Zones() { return [null]; }", false, "object");
        row("element-array", {}, {}, "export function Zones() { return [[]]; }", false, "object");
        row("empty-id", {}, {},
            "export function Zones() { return [{id:'',name:'A',size:[2,1],leds:[0,1],positions:[[0,0],[1,0]]}]; }",
            false, "id");
        row("bad-id-char", {}, {},
            "export function Zones() { return [{id:'a/b',name:'A',size:[2,1],leds:[0,1],positions:[[0,0],[1,0]]}]; }",
            false, "id");
        row("bad-id-leading-dash", {}, {},
            "export function Zones() { return [{id:'-a',name:'A',size:[2,1],leds:[0,1],positions:[[0,0],[1,0]]}]; }",
            false, "id");
        row("duplicate-id", {}, {}, R"JS(
export function Zones() {
    return [
        {id: 'ch1', name: 'First', size: [1, 1], leds: [0], positions: [[0, 0]]},
        {id: 'ch1', name: 'Second', size: [1, 1], leds: [1], positions: [[0, 0]]}
    ];
}
)JS", false, "Duplicate zone id");
        row("empty-name", {}, {},
            "export function Zones() { return [{id:'a',name:'',size:[2,1],leds:[0,1],positions:[[0,0],[1,0]]}]; }",
            false, "name");
        row("long-name", {}, {},
            "export function Zones() { return [{id:'a',name:'x'.repeat(65),size:[2,1],leds:[0,1],positions:[[0,0],[1,0]]}]; }",
            false, "64 UTF-8 bytes");
        row("bad-size", {}, {},
            "export function Zones() { return [{id:'a',name:'A',size:[0,1],leds:[0,1],positions:[[0,0],[1,0]]}]; }",
            false, "size");
        row("unknown-led-high", {}, {},
            "export function Zones() { return [{id:'a',name:'A',size:[2,1],leds:[0,2],positions:[[0,0],[1,0]]}]; }",
            false, "unknown LED");
        row("unknown-led-negative", {}, {},
            "export function Zones() { return [{id:'a',name:'A',size:[2,1],leds:[-1,1],positions:[[0,0],[1,0]]}]; }",
            false, "unknown LED");
        row("unknown-led-fraction", {}, {},
            "export function Zones() { return [{id:'a',name:'A',size:[2,1],leds:[0.5,1],positions:[[0,0],[1,0]]}]; }",
            false, "unknown LED");
        row("repeated-led-same-zone", {}, {},
            "export function Zones() { return [{id:'a',name:'A',size:[2,1],leds:[0,0],positions:[[0,0],[1,0]]}]; }",
            false, "repeats LED");
        row("repeated-led-across-zones", {}, {}, R"JS(
export function Zones() {
    return [
        {id: 'a', name: 'A', size: [2, 1], leds: [0, 1], positions: [[0, 0], [1, 0]]},
        {id: 'b', name: 'B', size: [1, 1], leds: [1], positions: [[0, 0]]}
    ];
}
)JS", false, "repeats LED");
        row("uncovered-led", {}, {},
            "export function Zones() { return [{id:'a',name:'A',size:[1,1],leds:[0],positions:[[0,0]]}]; }",
            false, "missing LED");
        row("positions-mismatch", {}, {},
            "export function Zones() { return [{id:'a',name:'A',size:[2,1],leds:[0,1],positions:[[0,0]]}]; }",
            false, "positions");
        row("position-out-of-zone-size", {}, {},
            "export function Zones() { return [{id:'a',name:'A',size:[1,1],leds:[0,1],positions:[[0,0],[1,0]]}]; }",
            false, "positions[1]");
    }

    void zonesMetadata()
    {
        QFETCH(QString, replace);
        QFETCH(QString, with);
        QFETCH(QString, extra);
        QFETCH(bool, accepted);
        QFETCH(QString, error);
        const QString path = plugin(extra, replace, with);
        PluginHost host;
        QCOMPARE(host.load(path), accepted);
        PluginMetadata metadata;
        QString probeError;
        QCOMPARE(PluginHost::probe(path, &metadata, &probeError), accepted);
        if (!accepted) {
            QVERIFY(host.failed());
            QVERIFY2(host.error().contains(error), qPrintable(host.error()));
            QVERIFY2(probeError.contains(error), qPrintable(probeError));
        }
    }

    void zonesRuntimeUpdate()
    {
        // Shrinking a channel to 0 LEDs and growing it back updates zones while keeping flat colors.
        VirtualTransport transport;
        PluginHost host(&transport);
        const QString path = plugin(R"JS(
export function ControllableParameters() {
    return [{property: 'c1Count', label: 'Ch1', type: 'number', default: 2, min: 0, max: 4, step: 1}];
}
export function Zones() {
    const l1 = [], p1 = [];
    for (let i = 0; i < c1; ++i) { l1.push(i); p1.push([i, 0]); }
    const l2 = [], p2 = [];
    for (let i = 0; i < c2; ++i) { l2.push(c1 + i); p2.push([i, 0]); }
    return [
        {id: 'ch1', name: 'Channel 1', size: [Math.max(1, c1), 1], leds: l1, positions: p1},
        {id: 'ch2', name: 'Channel 2', size: [Math.max(1, c2), 1], leds: l2, positions: p2}
    ];
}
)JS",
            "export function Size() { return [2, 1]; }\n"
            "export function LedNames() { return ['A', 'B']; }\n"
            "export function LedPositions() { return [[0,0], [1,0]]; }\n"
            "export function Initialize() { }\n"
            "export function Render() { }",
            R"JS(
let c1 = 2, c2 = 1;
export function Size() { return [Math.max(1, c1, c2), 2]; }
export function LedNames() {
    const out = [];
    for (let i = 0; i < c1; ++i) out.push('C1-' + i);
    for (let i = 0; i < c2; ++i) out.push('C2-' + i);
    return out;
}
export function LedPositions() {
    const out = [];
    for (let i = 0; i < c1; ++i) out.push([i, 0]);
    for (let i = 0; i < c2; ++i) out.push([i, 1]);
    return out;
}
export function Initialize() { }
export function Render() {
    if (c1 !== c1Count) {
        c1 = c1Count;
        device.setLeds([], []);
        device.setSize(Size());
        device.setLeds(LedNames(), LedPositions());
        device.setZones(Zones());
    }
    const rgb = device.colors();
    device.write([0xaa].concat(rgb), rgb.length + 1);
}
)JS");
        QVERIFY2(host.load(path), qPrintable(host.error()));
        QVERIFY(host.initialize());
        QVERIFY(host.render({{1, 2, 3}, {4, 5, 6}, {7, 8, 9}}));
        QCOMPARE(transport.packets.last().bytes, QByteArray::fromHex("aa010203040506070809"));
        QVERIFY(host.setProperty("c1Count", 0));
        QVERIFY2(host.render({{1, 2, 3}, {4, 5, 6}, {7, 8, 9}}), qPrintable(host.error()));
        QCOMPARE(host.metadata().ledNames.size(), 1);
        QVERIFY(host.metadata().zones[0].leds.isEmpty());
        QCOMPARE(host.metadata().zones[1].leds, QList<int>({0}));
        QVERIFY(host.render({{9, 8, 7}}));
        QCOMPARE(transport.packets.last().bytes, QByteArray::fromHex("aa090807"));
        QVERIFY(host.setProperty("c1Count", 3));
        QVERIFY2(host.render({{9, 8, 7}}), qPrintable(host.error()));
        QCOMPARE(host.metadata().ledNames.size(), 4);
        QCOMPARE(host.metadata().zones[0].leds, QList<int>({0, 1, 2}));
        QCOMPARE(host.metadata().zones[1].leds, QList<int>({3}));

        // Forgetting device.setZones() after device.setLeds() fails the host.
        PluginHost forgotten;
        QVERIFY(forgotten.load(plugin(R"JS(
export function Zones() {
    return [{id: 'all', name: 'All', size: [2, 1], leds: [0, 1], positions: [[0, 0], [1, 0]]}];
}
)JS", "export function Initialize() { }",
            "export function Initialize() { device.setLeds(['Only'], [[0, 0]]); }")));
        QVERIFY(!forgotten.initialize());
        QVERIFY(forgotten.failed());
        QVERIFY2(forgotten.error().contains("setZones"), qPrintable(forgotten.error()));

        // Invalid setZones fails the host even when caught in JS and keeps previous zones intact.
        PluginHost caught;
        QVERIFY(caught.load(plugin(R"JS(
export function Zones() {
    return [{id: 'all', name: 'All', size: [2, 1], leds: [0, 1], positions: [[0, 0], [1, 0]]}];
}
)JS", "export function Initialize() { }", R"JS(
export function Initialize() {
    try { device.setZones([{id: 'bad', name: 'Bad', size: [1, 1], leds: [99], positions: [[0, 0]]}]); }
    catch (e) {}
}
)JS")));
        QVERIFY(!caught.initialize());
        QVERIFY(caught.failed());
        QCOMPARE(caught.metadata().zones.size(), 1);
        QCOMPARE(caught.metadata().zones[0].id, QString("all"));
    }

    void invalidMetadata_data()
    {
        QTest::addColumn<QString>("from");
        QTest::addColumn<QString>("to");
        QTest::addColumn<QString>("extra");
        QTest::addColumn<QString>("error");
        auto row = [](const char *name, QString from, QString to, QString extra, QString error) {
            QTest::newRow(name) << from << to << extra << error;
        };
        row("missing", "export function Name()", "function Name()", {}, "Name");
        row("not callable", "export function Name() { return 'Test'; }",
            "export const Name = 5;", {}, "Name");
        row("name", "return 'Test'", "return 3", {}, "Name");
        row("publisher", {}, {}, "export function Publisher() { return false; }", "Publisher");
        row("type", "return 'virtual'", "return 'usb'", {}, "Type");
        row("size type", "return [2, 1]", "return '2,1'", {}, "Size");
        row("size length", "return [2, 1]", "return [2]", {}, "Size");
        row("size limit", "return [2, 1]", "return [65537,1]", {}, "Size");
        row("names limit", "return ['A', 'B']", "return Array(65537)", {}, "LedNames");
        row("names empty", "return ['A', 'B']", "return ['', 'B']", {}, "LedNames[0]");
        row("position type", "return [[0,0], [1,0]]", "return {}", {}, "LedPositions");
        row("position pair", "return [[0,0], [1,0]]", "return [[0,0], [1]]", {}, "LedPositions");
        row("size", "return [2, 1]", "return [0, 1]", {}, "Size");
        row("names", "return ['A', 'B']", "return 0", {}, "LedNames");
        row("name element", "return ['A', 'B']", "return ['A', 2]", {}, "LedNames[1]");
        row("length", "return [[0,0], [1,0]]", "return [[0,0]]", {}, "length mismatch");
        row("position", "return [[0,0], [1,0]]", "return [[0,0], [2,0]]", {}, "LedPositions[1]");
        row("fraction", "return [[0,0], [1,0]]", "return [[0,0], [0.5,0]]", {}, "LedPositions[1]");
        row("lifecycle", "export function Render()", "function Render()", {}, "Render");
        row("hid ids", "return 'virtual'", "return 'hid'", {}, "VendorId");
        row("bad id", "return 'virtual'", "return 'hid'",
            "export function VendorId() { return -1; }", "VendorId");
        row("product", "return 'virtual'", "return 'hid'",
            "export function VendorId() { return 1; }\n"
            "export function ProductId() { return '2'; }", "ProductId");
        row("validate type", {}, {}, "export function Validate() { return true; }", "Validate");
        row("parameters limit", {}, {},
            "export function ControllableParameters() { return Array(257); }", "array");
        row("parameters array", {}, {}, "export function ControllableParameters() { return {}; }", "array");
        const QString prefix = "export function ControllableParameters() { return [";
        const QString suffix = "]; }";
        const QString good = "{property:'level',label:'Level',type:'number',default:1,min:0,max:2,step:1}";
        row("duplicate", {}, {}, prefix + good + "," + good + suffix, "duplicate");
        for (const QString bad : {
             "{property:'device',label:'x',type:'boolean',default:true}",
             "{property:'for',label:'x',type:'boolean',default:true}",
             "{property:'x',label:2,type:'boolean',default:true}",
             "{property:'x',label:'x',type:'other',default:1}",
             "{property:'x',label:'x',type:'number'}",
             "{property:'x',label:'x',type:'number',default:3,min:0,max:2}",
             "{property:'x',label:'x',type:'number',default:1,min:2,max:0}",
             "{property:'x',label:'x',type:'number',default:1,step:0}",
             "{property:'x',label:'x',type:'number',default:1,min:'0'}",
             "{property:'x',label:'x',type:'boolean',default:1}",
             "{property:'x',label:'x',type:'color',default:'red'}",
             "{property:'x',label:'x',type:'color',default:'accent'}",
             "{property:'x',label:'x',type:'combobox',default:'a',values:[]}",
             "{property:'x',label:'x',type:'combobox',default:'a',values:['a','a']}",
             "{property:'x',label:'x',type:'combobox',default:'b',values:['a']}",
             "{property:'x',label:'x',type:'boolean',default:true,values:['a']}"}) {
            row(qPrintable(bad), {}, {}, prefix + bad + suffix, "invalid parameter");
        }
    }

    void invalidMetadata()
    {
        QFETCH(QString, from);
        QFETCH(QString, to);
        QFETCH(QString, extra);
        QFETCH(QString, error);
        PluginHost host;
        QVERIFY(!host.load(plugin(extra, from, to)));
        QVERIFY2(host.error().contains(error), qPrintable(host.error()));
        QVERIFY(host.failed());
    }

    void probeAndValidate()
    {
        const QString ids = "export function VendorId() { return 0x1234; }\n"
                            "export function ProductId() { return 0xabcd; }\n";
        QString path = plugin(ids + "export function Validate(e) { return e.interface === 2 && "
                              "e.usage === 3 && e.usagePage === 4 && e.collection === 5; }",
                              "return 'virtual'", "return 'hid'");
        PluginMetadata metadata;
        QString error;
        bool accepted = false;
        QVERIFY(PluginHost::probe(path, &metadata, &error,
                                 {{"interface", 2}, {"usage", 3}, {"usagePage", 4}, {"collection", 5}},
                                 &accepted));
        QVERIFY(accepted);
        QCOMPARE(metadata.vendorId, 0x1234);
        QCOMPARE(metadata.productId, 0xabcd);
        QVERIFY(PluginHost::probe(path, &metadata, &error, {{"interface", 1}}, &accepted));
        QVERIFY(!accepted);
        QVERIFY(PluginHost::probe(plugin(), &metadata, &error, {}, &accepted));
        QVERIFY(accepted);
        PluginHost bad;
        QVERIFY(bad.load(plugin(ids + "export function Validate() { return 1; }",
                                "return 'virtual'", "return 'hid'")));
        QVERIFY(!bad.validateEndpoint({}, &accepted));
        QVERIFY(bad.error().contains("boolean"));
    }

    void lifecycleAndIo()
    {
        VirtualTransport transport;
        transport.replies.enqueue(QByteArray::fromHex("040506"));
        transport.featureReplies.enqueue(QByteArray::fromHex("0708"));
        PluginHost host(&transport);
        const QString extra = R"JS(
function check(ok) { if (!ok) throw new Error('assertion failed'); }
let order = '';
)JS";
        QString path = plugin(extra, "export function Initialize() { }", R"JS(
export function Initialize() {
    order += 'I';
    device.name = 'Renamed';
    device.write([1, 2], 4);
    device.write(new Uint8Array([3, 4]), 1);
    check(device.read(2, 5).join() === '4,5');
    check(device.read(2, 0).length === 0);
    check(device.sendFeatureReport([9], 2) === 2);
    check(device.getFeatureReport(7, 4).join() === '7,8');
}
)JS");
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QString source = QString::fromUtf8(file.readAll());
        file.close();
        source.replace("export function Render() { }", R"JS(
export function Render() {
    check(order === 'I');
    order += 'R';
    check(device.color(0, 0).join() === '1,2,3');
    check(device.color(-1, 0).join() === '0,0,0');
    check(device.color(1, 8).join() === '0,0,0');
    check(device.colors().join() === '1,2,3,4,5,6');
}
)JS");
        source.replace("export function Shutdown(suspending) { }", R"JS(
export function Shutdown(suspending) {
    check(order === 'IR' && suspending === true);
    device.write([42], 1);
}
)JS");
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(source.toUtf8());
        file.close();
        QVERIFY2(host.load(path), qPrintable(host.error()));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QCOMPARE(host.name(), QString("Renamed"));
        QVERIFY2(host.render({{1,2,3}, {4,5,6}}), qPrintable(host.error()));
        QVERIFY(host.shutdown(true));
        QCOMPARE(transport.packets.size(), 7);
        QCOMPARE(transport.packets[0].bytes, QByteArray::fromHex("01020000"));
        QCOMPARE(transport.packets[1].bytes, QByteArray::fromHex("03"));
        QCOMPARE(transport.packets[2].kind, VirtualTransport::Packet::Read);
        QCOMPARE(transport.packets[2].timeoutMs, 5);
        QCOMPARE(transport.packets[4].bytes, QByteArray::fromHex("0900"));
        QCOMPARE(transport.packets[5].reportId, 7);
        QCOMPARE(transport.packets[6].bytes, QByteArray::fromHex("2a"));
    }

    void runtimeValidation_data()
    {
        QTest::addColumn<QString>("body");
        for (const QString body : {"device.setSize([1,1]);", "device.setSize([2.5,1]);",
             "device.setLeds(['A'], []);", "device.setLeds(['A'], [[2,0]]);",
             "device.write([256], 1);", "device.write('x', 1);", "device.write([], -1);",
             "device.read(1, 1001);", "device.getFeatureReport(256,1);", "device.pause(1001);"}) {
            QTest::newRow(qPrintable(body)) << body;
        }
    }

    void runtimeValidation()
    {
        QFETCH(QString, body);
        VirtualTransport transport;
        PluginHost host(&transport);
        QVERIFY(host.load(plugin({}, "export function Initialize() { }",
                                 "export function Initialize() { " + body + " }")));
        QVERIFY(!host.initialize());
        QVERIFY(host.failed());
        QCOMPARE(host.metadata().size, QSize(2, 1));
        QCOMPARE(host.metadata().ledNames.size(), 2);
        QVERIFY(transport.packets.isEmpty());
    }

    void absentRequiresBoolean_data()
    {
        QTest::addColumn<QString>("argument");
        for (const auto *value : {"0", "1", "'true'", "null", "undefined", "[]", "{}", "new Boolean(true)"}) {
            QTest::newRow(value) << QString(value);
        }
        QTest::newRow("omitted") << QString();
    }

    void absentRequiresBoolean()
    {
        QFETCH(QString, argument);
        VirtualTransport transport;
        PluginHost host(&transport);
        QVERIFY(host.load(plugin({}, "export function Initialize() { }",
                                 QString("export function Initialize() { device.setAbsent(%1); }").arg(argument))));
        QVERIFY(!host.initialize());
        QVERIFY(host.failed());
        QVERIFY(!host.absent());
        QVERIFY2(host.error().contains("Error: setAbsent requires a boolean"), qPrintable(host.error()));
    }

    void absentChangesDuringRender()
    {
        PluginHost host;
        QVERIFY(host.load(plugin("let calls = 0;\n", "export function Render() { }", R"JS(
export function Render() {
    const values = [true, false, false, true, true, 'true'];
    device.setAbsent(values[calls++]);
}
)JS")));
        QVERIFY(host.initialize());
        QVERIFY(!host.absent());
        const QList<QRgb> colors = {qRgb(0, 0, 0), qRgb(0, 0, 0)};
        for (bool absent : {true, false, false, true, true}) {
            QVERIFY2(host.renderFrame(colors), qPrintable(host.error()));
            QCOMPARE(host.absent(), absent);
            QVERIFY(!host.failed());
        }
        QVERIFY(!host.renderFrame(colors));
        QVERIFY(host.failed());
        QVERIFY(!host.absent());
        QVERIFY2(host.error().contains("Error: setAbsent requires a boolean"), qPrintable(host.error()));
    }

    void failedHostIsNeverAbsent_data()
    {
        QTest::addColumn<bool>("failInInitialize");
        QTest::newRow("initialize") << true;
        QTest::newRow("render") << false;
    }

    void failedHostIsNeverAbsent()
    {
        QFETCH(bool, failInInitialize);
        const QString function = failInInitialize ? "Initialize" : "Render";
        const QString signature = "export function " + function + "()";
        PluginHost host;
        QVERIFY(host.load(plugin({}, signature + " { }",
            signature + " { device.setAbsent(true); throw new Error('lifecycle failed'); }")));
        QCOMPARE(host.initialize(), !failInInitialize);
        if (!failInInitialize) {
            QVERIFY(!host.renderFrame({qRgb(0, 0, 0), qRgb(0, 0, 0)}));
        }
        QVERIFY(host.failed());
        QVERIFY(!host.absent());
        QVERIFY2(host.error().contains("Error: lifecycle failed"), qPrintable(host.error()));
    }

    void absentOnlyInInitializeAndRender()
    {
        const QString diagnostic = "setAbsent is only available during Initialize and Render";
        VirtualTransport transport;
        PluginHost module(&transport);
        QVERIFY(!module.load(plugin("device.setAbsent(true);")));
        QVERIFY2(module.error().contains(diagnostic), qPrintable(module.error()));

        const auto metadataPath = plugin({}, "return 'Test'", "device.setAbsent(true); return 'Test'");
        PluginHost metadata(&transport);
        QVERIFY(!metadata.load(metadataPath));
        QVERIFY2(metadata.error().contains(diagnostic), qPrintable(metadata.error()));
        QString error;
        QVERIFY(!PluginHost::probe(metadataPath, nullptr, &error));
        QVERIFY2(error.contains(diagnostic), qPrintable(error));

        const auto validatePath = plugin(
            "export function VendorId() { return 1; }\n"
            "export function ProductId() { return 2; }\n"
            "export function Validate() { device.setAbsent(true); return true; }",
            "return 'virtual'", "return 'hid'");
        PluginHost validate(&transport);
        QVERIFY(validate.load(validatePath));
        bool accepted = false;
        QVERIFY(!validate.validateEndpoint({}, &accepted));
        QVERIFY2(validate.error().contains(diagnostic), qPrintable(validate.error()));
        QVERIFY(!PluginHost::probe(validatePath, nullptr, &error, {}, &accepted));
        QVERIFY2(error.contains(diagnostic), qPrintable(error));

        PluginHost shutdown(&transport);
        QVERIFY(shutdown.load(plugin({}, "Shutdown(suspending) { }",
                                     "Shutdown(suspending) { device.setAbsent(true); }")));
        QVERIFY(shutdown.initialize());
        QVERIFY(!shutdown.shutdown(false));
        QVERIFY2(shutdown.error().contains(diagnostic), qPrintable(shutdown.error()));
        QVERIFY(!shutdown.absent());
    }

    void runtimeLayoutAndCaughtTransport()
    {
        VirtualTransport transport;
        transport.nextError = "expected failure";
        PluginHost host(&transport);
        QVERIFY(host.load(plugin({}, "export function Initialize() { }", R"JS(
export function Initialize() {
    let caught = false;
    try {
        device.write([1], 1);
    } catch (error) {
        caught = error instanceof Error && error.message === 'expected failure';
    }
    if (!caught) throw new Error('transport did not throw Error');
    device.setSize([3, 2]);
    device.setLeds(['New'], [[2, 1]]);
    if (!Array.isArray(device.colors()) || !Array.isArray(device.color(0,0))) {
        throw new Error('not plain arrays');
    }
    if (device.colors().join() !== '0,0,0') throw new Error('stale frame');
}
)JS")));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QCOMPARE(host.metadata().size, QSize(3, 2));
        QCOMPARE(host.metadata().ledNames, QStringList({"New"}));
        QCOMPARE(host.metadata().ledPositions, QList<QPoint>({QPoint(2, 1)}));
        QVERIFY(!host.render({}));
        QVERIFY(!host.failed());
        QVERIFY(!host.render({{256,0,0}}));
        QVERIFY(!host.failed());
        QVERIFY(host.render({{1,2,3}}));
        PluginHost independent;
        QVERIFY(independent.load(plugin()));
        QCOMPARE(independent.metadata().size, QSize(2, 1));
        QCOMPARE(independent.metadata().ledNames.size(), 2);
    }

    void probeCannotWrite()
    {
        PluginMetadata metadata;
        QString error;
        QVERIFY(!PluginHost::probe(plugin({}, "return 'Test'", "device.write([1], 1); return 'Test'"),
                                   &metadata, &error));
        QVERIFY(error.contains("No transport"));
    }

    void validateWatchdog()
    {
        PluginHost host(nullptr, 30);
        QVERIFY(host.load(plugin(
            "export function VendorId() { return 1; }\n"
            "export function ProductId() { return 2; }\n"
            "export function Validate() { while (true) {} }",
            "return 'virtual'", "return 'hid'")));
        bool accepted = false;
        QVERIFY(!host.validateEndpoint({}, &accepted));
        QVERIFY(host.failed());
        QVERIFY(host.error().contains("budget"));
    }

    void parameters()
    {
        PluginHost host;
        QString path = plugin(R"JS(
export function ControllableParameters() {
    return [
        {property:'level',label:'Level',type:'number',default:2,min:0,max:4,step:2},
        {property:'active',label:'Active',type:'boolean',default:true},
        {property:'tint',label:'Tint',type:'color',default:'#00ff00'},
        {property:'mode',label:'Mode',type:'combobox',default:'a',values:['a','b']}
    ];
}
)JS", "export function Render() { }", R"JS(
export function Render() {
    if (level !== 4 || device.property('level') !== level || active !== false ||
        tint !== '#abcdef' || mode !== 'b' || device.property('absent') !== undefined) {
        throw new Error('parameter mismatch');
    }
}
)JS");
        QVERIFY2(host.load(path), qPrintable(host.error()));
        QVERIFY(!host.setProperty("level", 5));
        QVERIFY(!host.setProperty("level", 3));
        QVERIFY(!host.setProperty("level", "2"));
        QVERIFY(!host.setProperty("active", 1));
        QVERIFY(!host.setProperty("tint", "red"));
        QVERIFY(!host.setProperty("tint", "accent"));
        QVERIFY(!host.setProperty("mode", "c"));
        QVERIFY(!host.setProperty("absent", 1));
        QVERIFY(host.setProperty("level", 4));
        QVERIFY(host.setProperty("active", false));
        QVERIFY(host.setProperty("tint", "#abcdef"));
        QVERIFY(host.setProperty("mode", "b"));
        QVERIFY(host.initialize());
        QVERIFY2(host.render({{0,0,0}, {0,0,0}}), qPrintable(host.error()));
    }

    void primitiveException()
    {
        PluginHost host;
        QVERIFY(host.load(plugin({}, "export function Initialize() { }",
                                 "export function Initialize() { throw 'primitive failure'; }")));
        QVERIFY(!host.initialize());
        QVERIFY(host.failed());
        QVERIFY(host.error().contains("primitive failure"));
    }

    void exceptionAndTransport()
    {
        VirtualTransport transport;
        PluginHost host(&transport);
        QString path = plugin({}, "export function Render() { }",
                              "export function Render() {\n throw new Error('broken');\n }");
        QVERIFY(host.load(path));
        QVERIFY(host.initialize());
        QVERIFY(!host.render({{0,0,0}, {0,0,0}}));
        QVERIFY(host.failed());
        QVERIFY(host.error().contains(path));
        QVERIFY(QRegularExpression(":\\d+:.*broken").match(host.error()).hasMatch());
        QVERIFY(!host.render({{0,0,0}, {0,0,0}}));
        PluginHost io(&transport);
        transport.nextError = "scripted transport failure";
        QVERIFY(io.load(plugin({}, "export function Initialize() { }",
                               "export function Initialize() { device.write([1], 1); }")));
        QVERIFY(!io.initialize());
        QVERIFY(io.error().contains("scripted transport failure"));
        QVERIFY(io.failed());
    }

    void watchdog_data()
    {
        QTest::addColumn<QString>("target");
        QTest::newRow("initialize") << QString("Initialize");
        QTest::newRow("render") << QString("Render");
        QTest::newRow("shutdown") << QString("Shutdown");
        QTest::newRow("metadata") << QString("Name");
        QTest::newRow("module") << QString("module");
        QTest::newRow("pause") << QString("pause");
        QTest::newRow("error getter") << QString("error getter");
        QTest::newRow("metadata getter") << QString("metadata getter");
    }

    void watchdog()
    {
        QFETCH(QString, target);
        PluginHost host(nullptr, 30);
        QString path;
        if (target == "error getter") {
            path = plugin({}, "export function Initialize() { }", R"JS(
export function Initialize() {
    const error = new Error('bad');
    Object.defineProperty(error, 'fileName', {get: function() { while (true) {} }});
    throw error;
}
)JS");
        } else if (target == "metadata getter") {
            path = plugin({}, "return ['A', 'B']", R"JS(
const names = ['A', 'B'];
Object.defineProperty(names, '0', {get: function() { while (true) {} }});
return names;
)JS");
        } else if (target == "module") {
            path = plugin("while (true) {};");
        } else if (target == "Name") {
            path = plugin({}, "return 'Test'", "while (true) {}");
        } else {
            QString function = target == "pause" ? "Initialize" : target;
            QString args = function == "Shutdown" ? "suspending" : "";
            path = plugin({}, "export function " + function + "(" + args + ") { }",
                          "export function " + function + "(" + args + ") { "
                          + (target == "pause" ? "device.pause(1000);" : "while (true) {}") + " }");
        }
        QElapsedTimer timer;
        timer.start();
        bool ok = host.load(path);
        if (ok) {
            ok = host.initialize();
        }
        if (ok && target == "Render") {
            ok = host.render({{0,0,0}, {0,0,0}});
        }
        if (ok && target == "Shutdown") {
            ok = host.shutdown(false);
        }
        QVERIFY(!ok);
        QVERIFY(host.failed());
        QVERIFY2(host.error().contains("budget"), qPrintable(host.error()));
        QVERIFY(timer.elapsed() >= 30);
        QVERIFY(timer.elapsed() < 1000);
        QVERIFY(!host.render({{0,0,0}, {0,0,0}}));
        PluginHost healthy;
        QVERIFY(healthy.load(plugin()));
        QVERIFY(healthy.initialize());
    }

    void noIoGlobals()
    {
        PluginHost host;
        QVERIFY(host.load(plugin({}, "export function Initialize() { }", R"JS(
export function Initialize() {
    for (const name of ['fetch', 'XMLHttpRequest', 'WebSocket', 'require', 'process',
                        'setTimeout', 'setInterval', 'console', 'Qt', 'File', 'QFile']) {
        if (eval('typeof ' + name) !== 'undefined') throw new Error(name + ' exposed');
    }
    if (typeof device.deleteLater !== 'undefined') throw new Error('QObject exposed');
}
)JS")));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
    }

    void budgetExpiryAndRuntimeFailureLogging()
    {
        static std::mutex logMutex;
        static QStringList warnings;
        auto clearWarnings = [&] {
            std::lock_guard<std::mutex> lock(logMutex);
            warnings.clear();
        };
        auto takeWarnings = [&] {
            std::lock_guard<std::mutex> lock(logMutex);
            auto copy = warnings;
            warnings.clear();
            return copy;
        };
        static QtMessageHandler previous = nullptr;
        previous = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &ctx,
                                             const QString &msg) {
            if (type == QtWarningMsg) {
                std::lock_guard<std::mutex> lock(logMutex);
                warnings.append(msg);
            }
            if (previous) {
                previous(type, ctx, msg);
            }
        });
        const auto restoreHandler = qScopeGuard([] { qInstallMessageHandler(previous); });

        // Ordinary runtime failures in Initialize, Render and healthy Shutdown are logged.
        clearWarnings();
        PluginHost initFail;
        initFail.setDeviceId("virtual:init");
        QVERIFY(initFail.load(plugin({}, "export function Initialize() { }",
                                     "export function Initialize() { throw new Error('init boom'); }")));
        QVERIFY(!initFail.initialize());
        auto logged = takeWarnings();
        QCOMPARE(logged.size(), 1);
        QVERIFY2(logged.first().contains("virtual:init") && logged.first().contains("Initialize failed")
                 && logged.first().contains("init boom"), qPrintable(logged.first()));

        PluginHost renderFail;
        renderFail.setDeviceId("virtual:render");
        QVERIFY(renderFail.load(plugin({}, "export function Render() { }",
                                       "export function Render() { throw new Error('render boom'); }")));
        QVERIFY(renderFail.initialize());
        QVERIFY(!renderFail.render({{0, 0, 0}, {0, 0, 0}}));
        logged = takeWarnings();
        QCOMPARE(logged.size(), 1);
        QVERIFY2(logged.first().contains("virtual:render") && logged.first().contains("Render failed")
                 && logged.first().contains("render boom"), qPrintable(logged.first()));

        PluginHost shutdownFail;
        shutdownFail.setDeviceId("virtual:shutdown");
        QVERIFY(shutdownFail.load(plugin({}, "export function Shutdown(suspending) { }",
                                         "export function Shutdown() { throw new Error('shutdown boom'); }")));
        QVERIFY(shutdownFail.initialize());
        QVERIFY(!shutdownFail.shutdown(false));
        logged = takeWarnings();
        QCOMPARE(logged.size(), 1);
        QVERIFY2(logged.first().contains("virtual:shutdown") && logged.first().contains("Shutdown failed")
                 && logged.first().contains("shutdown boom"), qPrintable(logged.first()));

        // Budget expiry with zero bus operations reports 0 operations and slowest none.
        PluginHost spinHost(nullptr, 30);
        spinHost.setDeviceId("virtual:spin");
        QVERIFY(spinHost.load(plugin({}, "export function Render() { }",
                                     "export function Render() { while (true) {} }")));
        QVERIFY(spinHost.initialize());
        QVERIFY(!spinHost.render({{0, 0, 0}, {0, 0, 0}}));
        logged = takeWarnings();
        QCOMPARE(logged.size(), 1);
        QVERIFY2(logged.first().contains("virtual:spin") && logged.first().contains("Render exceeded 30 ms budget")
                 && logged.first().contains("bus operations 0") && logged.first().contains("slowest none"),
                 qPrintable(logged.first()));

        // Budget expiry while a bus write is still in progress counts that operation without payload bytes.
        class SlowWriteTransport final : public Transport
        {
        public:
            qint64 write(const QByteArray &bytes, QString *) override
            {
                QThread::msleep(80);
                return bytes.size();
            }
            QByteArray read(int, int, QString *) override { return {}; }
            qint64 sendFeatureReport(const QByteArray &bytes, QString *) override { return bytes.size(); }
            QByteArray getFeatureReport(int, int, QString *) override { return {}; }
        } slowTransport;
        PluginHost slowHost(&slowTransport, 30);
        slowHost.setDeviceId("virtual:slow");
        QVERIFY(slowHost.load(plugin({}, "export function Render() { }",
                                     "export function Render() { device.write([0xde, 0xad, 0xbe, 0xef], 4); }")));
        QVERIFY(slowHost.initialize());
        QVERIFY(!slowHost.render({{0, 0, 0}, {0, 0, 0}}));
        logged = takeWarnings();
        QCOMPARE(logged.size(), 1);
        const QString slowLine = logged.first();
        QVERIFY2(slowLine.contains("virtual:slow") && slowLine.contains("Render exceeded 30 ms budget")
                 && slowLine.contains("bus operations 1"), qPrintable(slowLine));
        const QRegularExpression slowRe(R"(elapsed (\d+) ms, bus operations 1, slowest write \((\d+) ms\))");
        const auto match = slowRe.match(slowLine);
        QVERIFY2(match.hasMatch(), qPrintable(slowLine));
        QVERIFY2(match.captured(1).toInt() >= 70 && match.captured(2).toInt() >= 70, qPrintable(slowLine));
        QVERIFY2(!slowLine.toLower().contains("dead"), qPrintable(slowLine));
        QVERIFY2(!slowLine.toLower().contains("beef"), qPrintable(slowLine));
    }
};

int runPluginTests(int argc, char **argv)
{
    PluginTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "plugin_tests.moc"
