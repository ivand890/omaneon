#include "pluginhost.h"
#include "virtualtransport.h"
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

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
        QVERIFY(host.render({{1,2,3}, {4,5,6}}));
        QVERIFY(host.shutdown(false));
        QVERIFY(!host.render({{1,2,3}, {4,5,6}}));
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
};

int runPluginTests(int argc, char **argv)
{
    PluginTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "plugin_tests.moc"
