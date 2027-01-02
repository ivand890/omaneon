#include "displaytext.h"
#include "effectrenderer.h"
#include "pluginhost.h"
#include "translator.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJSEngine>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

class I18nTests : public QObject
{
    Q_OBJECT
private slots:
    void errorParts();
    void sanitizeDisplayText();
    void dynamicLookup();
    void bundledCatalog();
};

void I18nTests::errorParts()
{
    const auto parts = DisplayText::error("/tmp/plugin.js:42: Error: Fixed message");
    QCOMPARE(parts["file"].toString(), QString("/tmp/plugin.js"));
    QCOMPARE(parts["line"].toString(), QString("42"));
    QCOMPARE(parts["message"].toString(), QString("Fixed message"));
    for (const auto &opaque : {QString(), QString("Unknown error"),
                               QString("file:2: TypeError: invalid")}) {
        QCOMPARE(DisplayText::error(opaque)["message"].toString(), opaque);
        QVERIFY(DisplayText::error(opaque)["file"].toString().isEmpty());
    }
}

void I18nTests::sanitizeDisplayText()
{
    const QChar repl(QChar::ReplacementCharacter);
    // Clean text (ASCII, spaces, HTML-like chars, accented UTF-8, non-BMP emoji) stays unchanged.
    for (const QString &clean : {QString(), QStringLiteral("Solid"),
                                 QStringLiteral("<b>Bright</b> #1 50% café"),
                                 QString::fromUtf8("\xF0\x9F\x8C\x88 rainbow.qml")}) {
        QCOMPARE(DisplayText::sanitize(clean), clean);
    }

    // C0 controls, DEL, C1 controls, line/paragraph separators, and all 12 bidi controls.
    const QList<ushort> unsafeCodes{
        0x0000, 0x0007, 0x0008, 0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x001B, 0x001F,
        0x007F, 0x0080, 0x0085, 0x009B, 0x009F,
        0x2028, 0x2029,
        0x061C, 0x200E, 0x200F,
        0x202A, 0x202B, 0x202C, 0x202D, 0x202E,
        0x2066, 0x2067, 0x2068, 0x2069
    };
    for (const ushort code : unsafeCodes) {
        const QString input = QStringLiteral("a") + QChar(code) + QStringLiteral("b");
        const QString expected = QStringLiteral("a") + repl + QStringLiteral("b");
        QCOMPARE(DisplayText::sanitize(input), expected);
    }

    const QString spoofed = QStringLiteral("safe") + QChar(0x202E) + QStringLiteral("lmq.png");
    QCOMPARE(DisplayText::sanitize(spoofed),
             QStringLiteral("safe") + repl + QStringLiteral("lmq.png"));
}

void I18nTests::dynamicLookup()
{
    QTemporaryDir dir;
    const auto write = [&](const QString &name, const QByteArray &data) {
        QFile file(dir.filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(data);
    };
    write("language", "fr\n");
    write("fr.json", R"({"Speed":"Vitesse"})");
    Translator translator(dir.filePath("language"), dir.path());
    QCOMPARE(translator.dynamic("Speed"), QString("Vitesse"));
    QCOMPARE(translator.dynamic("Unknown"), QString("Unknown"));
    write("language", "en\n");
    QTRY_COMPARE(translator.language(), QString("en"));
    QCOMPARE(translator.dynamic("Speed"), QString("Speed"));
}

void I18nTests::bundledCatalog()
{
    QFile catalog(QFINDTESTDATA("../src/i18n/en.json"));
    QVERIFY(catalog.open(QIODevice::ReadOnly));
    const auto entries = QJsonDocument::fromJson(catalog.readAll()).object();
    QSet<QString> sources;
    const auto parameters = [&](const QJsonArray &specs) {
        for (const auto &spec : specs) {
            const auto object = spec.toObject();
            sources.insert(object["label"].toString());
            for (const auto &value : object["values"].toArray()) {
                sources.insert(value.toString());
            }
        }
    };
    QDir plugins(QFINDTESTDATA("../plugins"));
    // Literal throw messages are intentionally restricted to quoted JS strings,
    // with escapes supported; concatenated/computed messages fall back at runtime.
    const QRegularExpression literals(
        R"re(throw\s+new\s+Error\(\s*("(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*')\s*\))re");
    const QRegularExpression names(R"re(device\.name\s*=\s*"([^"]+)")re");
    QJSEngine strings;
    for (const auto &name : plugins.entryList({"*.js"}, QDir::Files)) {
        PluginMetadata metadata;
        QString error;
        QVERIFY2(PluginHost::probe(plugins.filePath(name), &metadata, &error), qPrintable(error));
        sources.insert(metadata.name);
        for (const auto &zone : metadata.zones) {
            sources.insert(zone.name);
        }
        for (const auto &led : metadata.ledNames) {
            sources.insert(led);
        }
        QJsonArray specs;
        for (const auto &spec : metadata.parameters) {
            specs.append(QJsonObject::fromVariantMap(spec));
        }
        parameters(specs);
        QFile file(plugins.filePath(name));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto text = QString::fromUtf8(file.readAll());
        auto matches = literals.globalMatch(text);
        while (matches.hasNext()) {
            const auto literal = matches.next().captured(1);
            // Decode JS escapes without evaluating any plugin code or accessing a transport.
            const auto value = strings.evaluate(literal);
            QVERIFY2(!value.isError(), qPrintable(literal));
            sources.insert(value.toString());
        }
        matches = names.globalMatch(text);
        while (matches.hasNext()) {
            sources.insert(matches.next().captured(1));
        }
    }
    EffectRenderer renderer;
    QString error;
    QVERIFY2(renderer.initialize(&error), qPrintable(error));
    const auto effects = renderer.discover({QFINDTESTDATA("../effects")});
    QCOMPARE(effects.size(), 7);
    for (const auto &effect : effects) {
        const auto object = effect.toObject();
        QVERIFY2(object["error"].toString().isEmpty(), qPrintable(object["error"].toString()));
        sources.insert(object["name"].toString());
        sources.insert(object["description"].toString());
        parameters(object["parameters"].toArray());
    }
    sources.remove(QString());
    QStringList missing;
    for (const auto &source : sources) {
        if (!entries.contains(source)) {
            missing.append(source);
        }
    }
    missing.sort();
    QVERIFY2(missing.isEmpty(), qPrintable("Missing catalog keys:\n" + missing.join('\n')));
}

int runI18nTests(int argc, char **argv)
{
    I18nTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "i18n_tests.moc"
