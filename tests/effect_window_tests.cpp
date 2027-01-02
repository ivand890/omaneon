#include "daemon.h"
#include "daemonclient.h"
#include "effectfiles.h"
#include "theme.h"
#include "translator.h"
#include "virtualenumerator.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QUrl>
#include <QUuid>
#include <QtTest>
#include <functional>
#include <qpa/qplatformdialoghelper.h>
#include <sys/stat.h>

namespace {

void writeBytes(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}

QByteArray readBytes(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return file.readAll();
}

QByteArray makeEffect(const QString &name, const QString &color = "#22aa66")
{
    return QString(
               "// Custom test effect\n"
               "import QtQuick\n"
               "Item {\n"
               "    readonly property string name: \"%1\"\n"
               "    Rectangle { anchors.fill: parent; color: \"%2\" }\n"
               "}\n")
        .arg(name, color)
        .toUtf8();
}

QQuickItem *findItem(QObject *root, const QString &name)
{
    if (!root) {
        return nullptr;
    }
    if (auto *item = qobject_cast<QQuickItem *>(root)) {
        if (item->objectName() == name) {
            return item;
        }
        for (auto *child : item->childItems()) {
            if (auto *found = findItem(child, name)) {
                return found;
            }
        }
    }
    return root->findChild<QQuickItem *>(name);
}

QObject *findObject(QObject *root, const QString &name)
{
    if (!root) {
        return nullptr;
    }
    return root->findChild<QObject *>(name);
}

QJsonObject rpcCall(QLocalSocket &socket, const QString &method, const QJsonObject &params = {})
{
    socket.write(QJsonDocument(QJsonObject{{"id", 1}, {"method", method}, {"params", params}})
                     .toJson(QJsonDocument::Compact) + '\n');
    QElapsedTimer timer;
    timer.start();
    while (!socket.canReadLine() && timer.elapsed() < 5000) {
        QTest::qWait(1);
    }
    return QJsonDocument::fromJson(socket.readLine()).object();
}

struct WindowHarness {
    QTemporaryDir root;
    QString configDir;
    QString userEffectsDir;
    QString workDir;
    QString socketPath;
    VirtualEnumerator enumerator;
    std::unique_ptr<Daemon> daemon;
    QLocalSocket control;
    std::unique_ptr<Theme> theme;
    std::unique_ptr<Translator> translator;
    std::unique_ptr<DaemonClient> client;
    std::unique_ptr<QQmlApplicationEngine> engine;
    QQuickWindow *window = nullptr;
    QList<QQmlError> warnings;
    QByteArray prevConfig;
    QByteArray prevTheme;
    QByteArray prevEffects;

    WindowHarness() : enumerator(1) {}

    ~WindowHarness()
    {
        engine.reset();
        client.reset();
        control.abort();
        daemon.reset();
        restoreEnv("OMANEON_CONFIG_DIR", prevConfig);
        restoreEnv("OMANEON_THEME_DIR", prevTheme);
        restoreEnv("OMANEON_EFFECT_PATH", prevEffects);
    }

    static void restoreEnv(const char *key, const QByteArray &val)
    {
        if (val.isNull()) {
            qunsetenv(key);
        } else {
            qputenv(key, val);
        }
    }

    void prepareDirs()
    {
        QVERIFY(root.isValid());
        prevConfig = qgetenv("OMANEON_CONFIG_DIR");
        prevTheme = qgetenv("OMANEON_THEME_DIR");
        prevEffects = qgetenv("OMANEON_EFFECT_PATH");
        configDir = root.filePath("config");
        userEffectsDir = root.filePath("user-effects");
        workDir = root.filePath("work");
        socketPath = root.filePath("daemon.sock");
        QVERIFY(QDir().mkpath(configDir + "/theme"));
        QVERIFY(QDir().mkpath(userEffectsDir));
        QVERIFY(QDir().mkpath(workDir));
        QVERIFY(QDir().mkpath(root.filePath("plugins")));
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"),
                            root.filePath("plugins/virtual.js")));
        writeBytes(configDir + "/theme/colors.toml",
                   "mode = \"dark\"\naccent = \"#7aa2f7\"\nbackground = \"#1a1b26\"\n"
                   "lighter_background = \"#24283b\"\nforeground = \"#a9b1d6\"\n");
        qputenv("OMANEON_CONFIG_DIR", configDir.toUtf8());
        qputenv("OMANEON_THEME_DIR", configDir.toUtf8());
        qputenv("OMANEON_EFFECT_PATH", userEffectsDir.toUtf8());
    }

    void start(int pollIntervalMs = 60000, const QString &initialEffect = "rainbow")
    {
        daemon = std::make_unique<Daemon>(socketPath, &enumerator,
                                          QStringList{root.filePath("plugins")});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        control.connectToServer(socketPath);
        QVERIFY(control.waitForConnected());
        if (!initialEffect.isEmpty()) {
            const auto reply = rpcCall(control, "effect.set", {{"id", initialEffect}});
            QVERIFY2(!reply.contains("error"), qPrintable(QJsonDocument(reply).toJson()));
        }

        theme = std::make_unique<Theme>(configDir, nullptr, "/nonexistent/hyprctl");
        translator = std::make_unique<Translator>(configDir + "/language", ":/i18n");
        client = std::make_unique<DaemonClient>(socketPath);
        client->startMonitoring(pollIntervalMs);

        engine = std::make_unique<QQmlApplicationEngine>();
        QObject::connect(engine.get(), &QQmlEngine::warnings, engine.get(),
                         [this](const QList<QQmlError> &errors) { warnings.append(errors); });
        engine->rootContext()->setContextProperty("theme", theme.get());
        engine->rootContext()->setContextProperty("translator", translator.get());
        engine->rootContext()->setContextProperty("daemonClient", client.get());
        engine->load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine->rootObjects().isEmpty());
        window = qobject_cast<QQuickWindow *>(engine->rootObjects().first());
        QVERIFY(window);
        QTRY_VERIFY(client->connected());
        QTRY_VERIFY(!client->effects().isEmpty());
        if (!initialEffect.isEmpty()) {
            QTRY_COMPARE(client->effect().value("id").toString(), initialEffect);
        }
    }

    QQuickItem *item(const QString &name) const { return findItem(window->contentItem(), name); }
    QObject *obj(const QString &name) const { return findObject(window, name); }

    void clickItem(const QString &name)
    {
        QQuickItem *target = nullptr;
        QTRY_VERIFY2((target = item(name)) != nullptr && target->isVisible() && target->isEnabled(),
                     qPrintable("Not clickable: " + name));
        const QPoint pt = target->mapToScene(target->boundingRect().center()).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pt);
    }

    void pickImport(const QUrl &url)
    {
        QObject *dialogs = obj("effectDialogs");
        QVERIFY(dialogs);
        QVERIFY(QMetaObject::invokeMethod(dialogs, "handleImportFilePicked",
                                          Q_ARG(QVariant, QVariant::fromValue(url))));
    }

    void cancelImportPicker()
    {
        QObject *dialogs = obj("effectDialogs");
        QVERIFY(dialogs);
        QVERIFY(QMetaObject::invokeMethod(dialogs, "handleImportPickerCancelled"));
    }

    void pickExport(const QVariantMap &entry, const QUrl &url)
    {
        QObject *dialogs = obj("effectDialogs");
        QVERIFY(dialogs);
        QVariant prepared;
        QVERIFY(QMetaObject::invokeMethod(dialogs, "prepareExportPicker",
                                          Q_RETURN_ARG(QVariant, prepared),
                                          Q_ARG(QVariant, entry)));
        QVERIFY(prepared.toBool());
        QVERIFY(QMetaObject::invokeMethod(dialogs, "handleExportFilePicked",
                                          Q_ARG(QVariant, QVariant::fromValue(url))));
    }

    QVariantMap findCatalogEntry(const QString &id, bool user) const
    {
        for (const auto &entry : client->effects()) {
            const auto map = entry.toMap();
            if (map.value("id").toString() == id && map.value("user").toBool() == user) {
                return map;
            }
        }
        return {};
    }

    void verifyNoWarnings() const
    {
        for (const auto &w : warnings) {
            qDebug().noquote() << w.toString();
        }
        QVERIFY2(warnings.isEmpty(), "Unexpected QML warnings");
    }
};

} // namespace

class EffectWindowTests : public QObject
{
    Q_OBJECT

private slots:
    void importWarningAcceptDeclineCancelAndBytesPinned()
    {
        WindowHarness h;
        h.prepareDirs();
        h.start(60000, "rainbow");

        const int initialCount = h.client->effects().size();
        QObject *dialog = h.obj("effectFileDialog");
        QQuickItem *effectList = h.item("effectList");
        QVERIFY(dialog && effectList);

        // Canceling the file picker changes nothing.
        h.cancelImportPicker();
        QVERIFY(!dialog->property("visible").toBool());
        QCOMPARE(h.client->effects().size(), initialCount);
        QCOMPARE(h.client->effect().value("id").toString(), QString("rainbow"));

        const QString sourcePath = h.workDir + "/sunset.qml";
        const QByteArray originalBytes = makeEffect("Sunset glow", "#ff6600");
        writeBytes(sourcePath, originalBytes);

        // Picking a file opens the trust warning dialog, names the file, and focuses Cancel.
        h.pickImport(QUrl::fromLocalFile(sourcePath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("import-trust"));
        auto *subject = h.item("effectDialogSubject");
        auto *warning = h.item("effectTrustWarning");
        auto *cancel = h.item("effectDialogCancel");
        auto *confirm = h.item("effectImportTrustConfirm");
        QVERIFY(subject && warning && cancel && confirm);
        QVERIFY(subject->property("text").toString().contains("sunset.qml"));
        QCOMPARE(subject->property("textFormat").toInt(), int(Qt::PlainText));
        QCOMPARE(warning->property("text").toString(), EffectFiles::trustWarning());
        QCOMPARE(warning->property("textFormat").toInt(), int(Qt::PlainText));
        QTRY_VERIFY(cancel->hasActiveFocus());

        // Attempting to submit without accepting trust is refused.
        QCOMPARE(h.client->submitEffectImport("sunset", false).value("state").toString(),
                 QString("error"));

        // Pressing Return immediately activates Cancel (not Import) and changes nothing.
        QTest::keyClick(h.window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(!QFileInfo::exists(h.userEffectsDir + "/sunset.qml"));
        QCOMPARE(h.client->effects().size(), initialCount);
        QCOMPARE(h.client->effect().value("id").toString(), QString("rainbow"));

        // Warning appears again on the next import, and bytes are read once before the warning.
        h.pickImport(QUrl::fromLocalFile(sourcePath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("import-trust"));
        QTRY_VERIFY(cancel->hasActiveFocus());

        // Mutate the source file on disk to broken QML after the warning appeared:
        // the already-read original bytes must be sent on acceptance.
        writeBytes(sourcePath, "import QtQuick\nItem { broken syntax !!! }");

        // Tab moves from Cancel to Import; Return accepts trust and imports.
        QTest::keyClick(h.window, Qt::Key_Tab);
        QTRY_VERIFY(confirm->hasActiveFocus());
        QTest::keyClick(h.window, Qt::Key_Return);

        QTRY_VERIFY(!dialog->property("visible").toBool());
        // Immediate refresh (poll is 60s), active effect stays rainbow, imported row is highlighted.
        QTRY_VERIFY(!h.findCatalogEntry("sunset", true).isEmpty());
        QCOMPARE(h.client->effect().value("id").toString(), QString("rainbow"));
        QCOMPARE(readBytes(h.userEffectsDir + "/sunset.qml"), originalBytes);

        QQuickItem *row = nullptr;
        QTRY_VERIFY((row = h.item("effectRow-user-sunset")) != nullptr);
        QVERIFY(row->property("isImported").toBool());
        QVERIFY(!row->property("isActive").toBool());
        auto *badge = h.item("effectUserBadge-sunset");
        QVERIFY(badge && badge->isVisible());
        QCOMPARE(effectList->property("currentItem").value<QQuickItem *>(), row);
        QTRY_VERIFY(effectList->hasActiveFocus());

        // Warning appears on every import, and paths with spaces/#/%/non-ASCII + HTML names work.
        const QString specialDir = h.workDir + "/share #1 50% café";
        const QString specialPath = specialDir + "/html_name.qml";
        const QByteArray htmlBytes = makeEffect("<b>Bright</b>", "#0088ff");
        writeBytes(specialPath, htmlBytes);
        h.pickImport(QUrl::fromLocalFile(specialPath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("import-trust"));
        QTRY_VERIFY(cancel->hasActiveFocus());
        h.clickItem("effectImportTrustConfirm");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!h.findCatalogEntry("html_name", true).isEmpty());
        auto *nameLabel = h.item("effectName-html_name");
        QVERIFY(nameLabel);
        QCOMPARE(nameLabel->property("text").toString(), QString("<b>Bright</b>"));
        QCOMPARE(nameLabel->property("textFormat").toInt(), int(Qt::PlainText));

        // Non-local URLs are rejected cleanly and drop any prior pending import state.
        h.pickImport(QUrl::fromLocalFile(specialPath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        h.pickImport(QUrl("https://example.com/remote.qml"));
        QTRY_COMPARE(dialog->property("mode").toString(), QString("import-error"));
        QVERIFY(!h.item("effectDialogError")->property("text").toString().isEmpty());
        QCOMPARE(h.client->submitEffectImport("html_name", true).value("state").toString(),
                 QString("error"));
        h.clickItem("effectDialogClose");
        QTRY_VERIFY(!dialog->property("visible").toBool());

        h.verifyNoWarnings();
    }

    void importTakenNamesInvalidIdsAndUnexpectedDaemonExists()
    {
        WindowHarness h;
        h.prepareDirs();
        h.start(60000, "rainbow");

        QObject *dialog = h.obj("effectFileDialog");
        QVERIFY(dialog);

        // 1. Taken bundled name ("solid.qml"): rename only, no Replace button, no CLI options in text.
        const QString bundledPath = h.workDir + "/solid.qml";
        const QByteArray solidV1 = makeEffect("My solid v1", "#113355");
        writeBytes(bundledPath, solidV1);
        h.pickImport(QUrl::fromLocalFile(bundledPath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        // Remove file before accepting trust to verify rename uses the same accepted bytes.
        QVERIFY(QFile::remove(bundledPath));
        h.clickItem("effectImportTrustConfirm");

        QTRY_COMPARE(dialog->property("mode").toString(), QString("import-id"));
        auto *idField = h.item("effectImportIdField");
        auto *replaceBtn = h.item("effectImportReplace");
        auto *errorLabel = h.item("effectDialogError");
        QVERIFY(idField && replaceBtn && errorLabel);
        QVERIFY(!replaceBtn->isVisible());
        const QString bundledErr = errorLabel->property("text").toString();
        QVERIFY(!bundledErr.isEmpty());
        QVERIFY(!bundledErr.contains("--as"));
        QVERIFY(!bundledErr.contains("--replace"));
        QTRY_VERIFY(idField->hasActiveFocus());

        idField->setProperty("text", QString("my_solid"));
        QTest::keyClick(h.window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!h.findCatalogEntry("my_solid", true).isEmpty());
        QCOMPARE(readBytes(h.userEffectsDir + "/my_solid.qml"), solidV1);
        QCOMPARE(h.client->effect().value("id").toString(), QString("rainbow"));

        // 2. Taken user name ("my_solid.qml"): rename AND explicit replace (never default).
        const QString userPath = h.workDir + "/my_solid.qml";
        const QByteArray solidV2 = makeEffect("My solid v2", "#224466");
        writeBytes(userPath, solidV2);
        h.pickImport(QUrl::fromLocalFile(userPath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        h.clickItem("effectImportTrustConfirm");

        QTRY_COMPARE(dialog->property("mode").toString(), QString("import-id"));
        QVERIFY(replaceBtn->isVisible());
        QVERIFY(replaceBtn->isEnabled());
        const QString existsErr = errorLabel->property("text").toString();
        QVERIFY(!existsErr.isEmpty());
        QVERIFY(!existsErr.contains("--replace"));

        // Pressing Return without changing the ID must NOT replace.
        QTRY_VERIFY(idField->hasActiveFocus());
        QTest::keyClick(h.window, Qt::Key_Return);
        QCOMPARE(dialog->property("mode").toString(), QString("import-id"));
        QCOMPARE(readBytes(h.userEffectsDir + "/my_solid.qml"), solidV1);

        // Typing another ID disables Replace and imports under the new ID.
        idField->setProperty("text", QString("my_solid_2"));
        QVERIFY(!replaceBtn->isEnabled());
        QTest::keyClick(h.window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!h.findCatalogEntry("my_solid_2", true).isEmpty());
        QCOMPARE(readBytes(h.userEffectsDir + "/my_solid_2.qml"), solidV2);
        QCOMPARE(readBytes(h.userEffectsDir + "/my_solid.qml"), solidV1);

        // Explicit replace overwrites the existing user effect.
        const QByteArray solidV3 = makeEffect("My solid v3", "#335577");
        writeBytes(userPath, solidV3);
        h.pickImport(QUrl::fromLocalFile(userPath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        h.clickItem("effectImportTrustConfirm");
        QTRY_COMPARE(dialog->property("mode").toString(), QString("import-id"));
        QVERIFY(replaceBtn->isVisible() && replaceBtn->isEnabled());
        h.clickItem("effectImportReplace");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_COMPARE(readBytes(h.userEffectsDir + "/my_solid.qml"), solidV3);

        // 3. Invalid ID from filename, and typed ID exceeding EffectFiles::MaxIdLength.
        const QString invalidPath = h.workDir + "/bad name!.qml";
        const QByteArray validBytes = makeEffect("Renamed valid", "#446688");
        writeBytes(invalidPath, validBytes);
        h.pickImport(QUrl::fromLocalFile(invalidPath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        h.clickItem("effectImportTrustConfirm");
        QTRY_COMPARE(dialog->property("mode").toString(), QString("import-id"));
        QVERIFY(!replaceBtn->isVisible());
        QVERIFY(!errorLabel->property("text").toString().isEmpty());

        idField->setProperty("text", QString(EffectFiles::MaxIdLength + 1, 'a'));
        QTest::keyClick(h.window, Qt::Key_Return);
        QCOMPARE(dialog->property("mode").toString(), QString("import-id"));
        QVERIFY(errorLabel->property("text").toString().contains(QString::number(EffectFiles::MaxIdLength)));

        idField->setProperty("text", QString("valid_name-1"));
        QTest::keyClick(h.window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!h.findCatalogEntry("valid_name-1", true).isEmpty());
        QCOMPARE(readBytes(h.userEffectsDir + "/valid_name-1.qml"), validBytes);

        // 4. Daemon effect_exists that the window did not expect (stale local list).
        const QByteArray sneakyV1 = makeEffect("Sneaky v1", "#111111");
        const auto extReply = rpcCall(h.control, "effects.import", {
            {"id", "sneaky"},
            {"data", QString::fromLatin1(sneakyV1.toBase64())},
            {"trust", true}
        });
        QVERIFY2(!extReply.contains("error"), qPrintable(QJsonDocument(extReply).toJson()));
        // Confirm client list is still stale (poll interval is 60s).
        QVERIFY(h.findCatalogEntry("sneaky", true).isEmpty());

        const QString sneakyPath = h.workDir + "/sneaky.qml";
        const QByteArray sneakyV2 = makeEffect("Sneaky v2", "#998877");
        writeBytes(sneakyPath, sneakyV2);
        h.pickImport(QUrl::fromLocalFile(sneakyPath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(QFile::remove(sneakyPath));
        h.clickItem("effectImportTrustConfirm");

        QTRY_COMPARE(dialog->property("mode").toString(), QString("import-id"));
        QVERIFY(replaceBtn->isVisible() && replaceBtn->isEnabled());
        QVERIFY(!errorLabel->property("text").toString().contains("--replace"));
        QCOMPARE(readBytes(h.userEffectsDir + "/sneaky.qml"), sneakyV1);

        h.clickItem("effectImportReplace");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_COMPARE(readBytes(h.userEffectsDir + "/sneaky.qml"), sneakyV2);
        QTRY_VERIFY(!h.findCatalogEntry("sneaky", true).isEmpty());

        h.verifyNoWarnings();
    }

    void importRejectedFilesKeepWindowAndActiveEffect()
    {
        WindowHarness h;
        h.prepareDirs();
        h.start(60000, "gradient");

        const auto setParam = rpcCall(h.control, "effect.set", {
            {"id", "gradient"}, {"parameters", QJsonObject{{"angle", 120}}}
        });
        QVERIFY(!setParam.contains("error"));

        QObject *dialog = h.obj("effectFileDialog");
        QVERIFY(dialog);

        auto verifyActiveUnchanged = [&] {
            QVERIFY(h.window->isVisible());
            const auto current = rpcCall(h.control, "effect.get").value("result").toObject();
            QCOMPARE(current.value("id").toString(), QString("gradient"));
            bool angleOk = false;
            for (const auto &spec : current.value("parameters").toArray()) {
                if (spec.toObject().value("property") == "angle"
                    && spec.toObject().value("value").toInt() == 120) {
                    angleOk = true;
                }
            }
            QVERIFY(angleOk);
        };

        // 1. Invalid QML rejected by daemon after trust confirmation.
        const QString badQml = h.workDir + "/bad_qml.qml";
        writeBytes(badQml, "import QtQuick\nItem { broken syntax here }\n");
        h.pickImport(QUrl::fromLocalFile(badQml));
        QTRY_VERIFY(dialog->property("opened").toBool());
        h.clickItem("effectImportTrustConfirm");
        QTRY_COMPARE(dialog->property("mode").toString(), QString("import-error"));
        QVERIFY(!h.item("effectDialogError")->property("text").toString().isEmpty());
        QVERIFY(!QFileInfo::exists(h.userEffectsDir + "/bad_qml.qml"));
        verifyActiveUnchanged();
        h.clickItem("effectDialogClose");
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // 2. Too large (> 256 KiB).
        const QString hugePath = h.workDir + "/too_big.qml";
        writeBytes(hugePath, QByteArray(EffectFiles::MaxBytes + 1, ' '));
        h.pickImport(QUrl::fromLocalFile(hugePath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("import-error"));
        QVERIFY(h.item("effectDialogError")->property("text").toString().contains("256 KiB"));
        verifyActiveUnchanged();
        h.clickItem("effectDialogClose");
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // 3. Invalid UTF-8.
        const QString badUtf8 = h.workDir + "/not_utf8.qml";
        writeBytes(badUtf8, QByteArray("\xff\xfe\x00invalid", 10));
        h.pickImport(QUrl::fromLocalFile(badUtf8));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("import-error"));
        QVERIFY(h.item("effectDialogError")->property("text").toString().contains("UTF-8"));
        verifyActiveUnchanged();
        h.clickItem("effectDialogClose");
        QTRY_VERIFY(!dialog->property("visible").toBool());

        h.verifyNoWarnings();
    }

    void exportExactBytesSpecialPathsAndOverwrite()
    {
        WindowHarness h;
        h.prepareDirs();
        // Pre-populate a user effect with BOM, CRLF, comments, and no trailing newline.
        const QByteArray exactSource =
            QByteArray("\xEF\xBB\xBF")
            + "// Keep CRLF and comments\r\n"
              "import QtQuick\r\n"
              "Item {\r\n"
              "    readonly property string name: \"Exact\"\r\n"
              "    Rectangle { anchors.fill: parent; color: \"#abcdef\" }\r\n"
              "}";
        writeBytes(h.userEffectsDir + "/exact_fx.qml", exactSource);
        h.start(60000, "rainbow");

        QObject *dialogs = h.obj("effectDialogs");
        QObject *exportPicker = h.obj("exportEffectFileDialog");
        QObject *dialog = h.obj("effectFileDialog");
        QVERIFY(dialogs && exportPicker && dialog);

        // Suggested export filename is <id>.qml, and the picker disables native overwrite prompts
        // so the window is the single place that confirms overwrites.
        const auto solidEntry = h.findCatalogEntry("solid", false);
        QVERIFY(!solidEntry.isEmpty());
        QVERIFY(exportPicker->property("options").toInt() & QFileDialogOptions::DontConfirmOverwrite);

        const QString emptyExportDir = h.workDir + "/empty-export";
        QVERIFY(QDir().mkpath(emptyExportDir));
        dialogs->setProperty("lastFolder", QUrl::fromLocalFile(emptyExportDir));
        QVERIFY(QMetaObject::invokeMethod(dialogs, "openExportPicker", Q_ARG(QVariant, solidEntry)));
        QTRY_VERIFY(exportPicker->property("visible").toBool());
        QCOMPARE(exportPicker->property("currentFolder").toUrl().toLocalFile(), emptyExportDir);
        QCOMPARE(exportPicker->property("selectedFile").toUrl().toLocalFile(),
                 emptyExportDir + "/solid.qml");
        QVERIFY(QMetaObject::invokeMethod(exportPicker, "close"));
        QTRY_VERIFY(!exportPicker->property("visible").toBool());

        // Export user effect to a path with spaces, #, % and non-ASCII: exact bytes round-trip.
        const auto exactEntry = h.findCatalogEntry("exact_fx", true);
        QVERIFY(!exactEntry.isEmpty());
        const QString outDir = h.workDir + "/export #1 50% café";
        QVERIFY(QDir().mkpath(outDir));
        const QString outPath = outDir + "/exported #1 50% café.qml";
        h.pickExport(exactEntry, QUrl::fromLocalFile(outPath));
        QTRY_COMPARE(readBytes(outPath), exactSource);
        QVERIFY(!dialog->property("visible").toBool());

        // Exporting over an existing file always asks in the window with Cancel focused.
        const QByteArray oldContent = "old content before overwrite";
        writeBytes(outPath, oldContent);
        h.pickExport(exactEntry, QUrl::fromLocalFile(outPath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("export-overwrite"));
        QCOMPARE(readBytes(outPath), oldContent);
        auto *cancel = h.item("effectDialogCancel");
        QVERIFY(cancel);
        QTRY_VERIFY(cancel->hasActiveFocus());
        // Pressing Return activates Cancel and leaves the existing file untouched.
        QTest::keyClick(h.window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(readBytes(outPath), oldContent);

        // Exporting again and clicking Replace overwrites the unchanged file.
        h.pickExport(exactEntry, QUrl::fromLocalFile(outPath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("export-overwrite"));
        QTRY_VERIFY(cancel->hasActiveFocus());
        h.clickItem("effectExportReplace");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(readBytes(outPath), exactSource);

        // Exporting to a directory stays an error.
        h.pickExport(solidEntry, QUrl::fromLocalFile(outDir));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("export-error"));
        QVERIFY(h.item("effectDialogError")->property("text").toString().contains("directory"));
        h.clickItem("effectDialogClose");
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // Reject non-local URL cleanly.
        h.pickExport(solidEntry, QUrl("https://example.com/solid.qml"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("export-error"));
        h.clickItem("effectDialogClose");
        QTRY_VERIFY(!dialog->property("visible").toBool());

        h.verifyNoWarnings();
    }

    void exportRaceAppearedOrChangedDestinationPromptsFirst()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString sockPath = root.filePath("mock.sock");
        const QString configDir = root.filePath("config");
        QVERIFY(QDir().mkpath(configDir + "/theme"));
        writeBytes(configDir + "/theme/colors.toml", "mode = \"dark\"\naccent = \"#7aa2f7\"\n");

        QLocalServer server;
        QVERIFY(server.listen(sockPath));

        Theme theme(configDir, nullptr, "/nonexistent/hyprctl");
        Translator translator(configDir + "/language", ":/i18n");
        DaemonClient client(sockPath);
        client.startMonitoring(60000);

        QTRY_VERIFY(server.hasPendingConnections());
        QLocalSocket *peer = server.nextPendingConnection();
        QVERIFY(peer);

        QQmlApplicationEngine engine;
        QList<QQmlError> warnings;
        connect(&engine, &QQmlEngine::warnings, this,
                [&](const QList<QQmlError> &errors) { warnings.append(errors); });
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);

        const QByteArray exportedBytes = makeEffect("Exported", "#4488cc");
        const QJsonArray fakeEffects{
            QJsonObject{{"id", "solid"}, {"name", "Solid"}, {"description", ""},
                        {"parameters", QJsonArray{}}, {"error", ""}, {"path", ":/effects/solid.qml"},
                        {"user", false}}
        };
        auto replyExport = [&](const QJsonValue &id) {
            peer->write(QJsonDocument(QJsonObject{
                            {"id", id},
                            {"result", QJsonObject{
                                {"id", "solid"},
                                {"data", QString::fromLatin1(exportedBytes.toBase64())}
                            }}
                        }).toJson(QJsonDocument::Compact) + '\n');
        };
        auto drainUntil = [&](const QString &wantedMethod) -> QJsonValue {
            QElapsedTimer timer;
            timer.start();
            while (timer.elapsed() < 5000) {
                while (peer->canReadLine()) {
                    const auto req = QJsonDocument::fromJson(peer->readLine()).object();
                    const QString method = req.value("method").toString();
                    const QJsonValue id = req.value("id");
                    if (method == wantedMethod) {
                        return id;
                    }
                    QJsonValue res = QJsonObject{};
                    if (method == "effects.list") {
                        res = fakeEffects;
                    } else if (method == "effect.get") {
                        res = QJsonObject{{"id", "solid"}, {"parameters", QJsonArray{}}};
                    } else if (method == "status") {
                        res = QJsonObject{{"version", "0.1.0"}, {"protocol", 1}, {"pid", 1},
                                          {"uptimeSeconds", 1}, {"effect", "solid"}};
                    } else if (method == "devices.list") {
                        res = QJsonArray{};
                    }
                    peer->write(QJsonDocument(QJsonObject{{"id", id}, {"result", res}})
                                    .toJson(QJsonDocument::Compact) + '\n');
                }
                QTest::qWait(1);
            }
            return {};
        };

        QTRY_VERIFY(client.connected());
        QVERIFY(!drainUntil("color.get").isUndefined());
        // Reply to color.get so all startup requests complete cleanly.
        QTRY_COMPARE(client.effects().size(), 1);

        QObject *dialogs = findObject(window, "effectDialogs");
        QObject *dialog = findObject(window, "effectFileDialog");
        QVERIFY(dialogs && dialog);

        const QVariantMap solidEntry = client.effects().first().toMap();

        // Case A: destination appears while effects.export is in flight -> must NOT overwrite silently.
        const QString appearedPath = root.filePath("appeared.qml");
        QVariant prepared;
        QVERIFY(QMetaObject::invokeMethod(dialogs, "prepareExportPicker",
                                          Q_RETURN_ARG(QVariant, prepared),
                                          Q_ARG(QVariant, solidEntry)));
        QVERIFY(QMetaObject::invokeMethod(dialogs, "handleExportFilePicked",
                                          Q_ARG(QVariant, QVariant::fromValue(QUrl::fromLocalFile(appearedPath)))));
        const QJsonValue exportReq1 = drainUntil("effects.export");
        QVERIFY(!exportReq1.isUndefined());
        writeBytes(appearedPath, "do not clobber me");
        replyExport(exportReq1);

        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("export-overwrite"));
        QCOMPARE(readBytes(appearedPath), QByteArray("do not clobber me"));
        auto *cancel = findItem(window->contentItem(), "effectDialogCancel");
        QVERIFY(cancel);
        QTRY_VERIFY(cancel->hasActiveFocus());
        // Cancel preserves the appeared file.
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(readBytes(appearedPath), QByteArray("do not clobber me"));

        // Case B: destination swapped AFTER the Replace prompt opened -> asks again with Cancel focused.
        const QString swappedPath = root.filePath("swapped.qml");
        writeBytes(swappedPath, "original content");
        QVERIFY(QMetaObject::invokeMethod(dialogs, "prepareExportPicker",
                                          Q_RETURN_ARG(QVariant, prepared),
                                          Q_ARG(QVariant, solidEntry)));
        QVERIFY(QMetaObject::invokeMethod(dialogs, "handleExportFilePicked",
                                          Q_ARG(QVariant, QVariant::fromValue(QUrl::fromLocalFile(swappedPath)))));
        const QJsonValue exportReq2 = drainUntil("effects.export");
        QVERIFY(!exportReq2.isUndefined());
        replyExport(exportReq2);

        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("export-overwrite"));
        QTRY_VERIFY(cancel->hasActiveFocus());

        // Swap the destination with a different file before clicking Replace.
        QVERIFY(QFile::remove(swappedPath));
        writeBytes(swappedPath, "swapped file content!");
        auto *replaceBtn = findItem(window->contentItem(), "effectExportReplace");
        QVERIFY(replaceBtn && replaceBtn->isVisible() && replaceBtn->isEnabled());
        const auto clickReplace = [&] {
            const QPoint pt = replaceBtn->mapToScene(replaceBtn->boundingRect().center()).toPoint();
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pt);
        };
        clickReplace();
        // Must NOT overwrite the swapped file; stays open, updates prompt, and re-focuses Cancel.
        QCOMPARE(readBytes(swappedPath), QByteArray("swapped file content!"));
        QCOMPARE(dialog->property("mode").toString(), QString("export-overwrite"));
        QVERIFY(dialog->property("visible").toBool());
        QVERIFY(findItem(window->contentItem(), "effectDialogMessage")
                    ->property("text").toString().contains("changed"));
        QTRY_VERIFY(cancel->hasActiveFocus());

        // Metadata-only change (chmod changes mode + ctime while size and mtime stay unchanged)
        // also re-prompts instead of overwriting.
        QCOMPARE(::chmod(QFile::encodeName(swappedPath).constData(), 0600), 0);
        clickReplace();
        QCOMPARE(readBytes(swappedPath), QByteArray("swapped file content!"));
        QCOMPARE(dialog->property("mode").toString(), QString("export-overwrite"));
        QTRY_VERIFY(cancel->hasActiveFocus());

        // Clicking Replace again with the destination matching the latest snapshot overwrites it.
        clickReplace();
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(readBytes(swappedPath), exportedBytes);

        // Case C: destination disappears before Replace -> writes with replace = false and succeeds.
        const QString vanishedPath = root.filePath("vanished.qml");
        writeBytes(vanishedPath, "will vanish");
        QVERIFY(QMetaObject::invokeMethod(dialogs, "prepareExportPicker",
                                          Q_RETURN_ARG(QVariant, prepared),
                                          Q_ARG(QVariant, solidEntry)));
        QVERIFY(QMetaObject::invokeMethod(dialogs, "handleExportFilePicked",
                                          Q_ARG(QVariant, QVariant::fromValue(QUrl::fromLocalFile(vanishedPath)))));
        const QJsonValue exportReq3 = drainUntil("effects.export");
        QVERIFY(!exportReq3.isUndefined());
        replyExport(exportReq3);

        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("export-overwrite"));
        QVERIFY(QFile::remove(vanishedPath));
        clickReplace();
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(readBytes(vanishedPath), exportedBytes);

        // Case D: destination is replaced by a directory before Replace -> error, never succeeds.
        const QString dirRacePath = root.filePath("became_dir.qml");
        writeBytes(dirRacePath, "initially a file");
        QVERIFY(QMetaObject::invokeMethod(dialogs, "prepareExportPicker",
                                          Q_RETURN_ARG(QVariant, prepared),
                                          Q_ARG(QVariant, solidEntry)));
        QVERIFY(QMetaObject::invokeMethod(dialogs, "handleExportFilePicked",
                                          Q_ARG(QVariant, QVariant::fromValue(QUrl::fromLocalFile(dirRacePath)))));
        const QJsonValue exportReq4 = drainUntil("effects.export");
        QVERIFY(!exportReq4.isUndefined());
        replyExport(exportReq4);

        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("export-overwrite"));
        QVERIFY(QFile::remove(dirRacePath));
        QVERIFY(QDir().mkpath(dirRacePath));
        clickReplace();
        QTRY_COMPARE(dialog->property("mode").toString(), QString("export-error"));
        QVERIFY(QFileInfo(dirRacePath).isDir());
        auto *closeBtn = findItem(window->contentItem(), "effectDialogClose");
        QVERIFY(closeBtn);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          closeBtn->mapToScene(closeBtn->boundingRect().center()).toPoint());
        QTRY_VERIFY(!dialog->property("visible").toBool());

        QVERIFY(warnings.isEmpty());
    }

    void deleteUserActiveBrokenAndDuplicateId()
    {
        WindowHarness h;
        h.prepareDirs();
        // Pre-populate a healthy user effect, a broken user effect, and a broken user shadow of bundled "solid".
        writeBytes(h.userEffectsDir + "/custom_a.qml", makeEffect("Custom A", "#123456"));
        writeBytes(h.userEffectsDir + "/broken_user.qml", "import QtQuick\nItem { broken syntax }\n");
        writeBytes(h.userEffectsDir + "/solid.qml", "import QtQuick\nItem { broken shadow }\n");
        h.start(60000, "solid");

        QObject *dialog = h.obj("effectFileDialog");
        QQuickItem *effectList = h.item("effectList");
        QVERIFY(dialog && effectList);

        // User effect is recognizable and offers Export and Delete; bundled offers only Export.
        QVERIFY(h.item("effectUserBadge-custom_a")->isVisible());
        QVERIFY(h.item("effectExport-user-custom_a")->isVisible());
        QVERIFY(h.item("effectDelete-user-custom_a")->isVisible());
        QVERIFY(h.item("effectExport-bundled-rainbow")->isVisible());
        QVERIFY(!h.item("effectDelete-user-rainbow"));

        // Same ID twice ("solid"): bundled healthy + broken user.
        auto *bundledSolidRow = h.item("effectRow-bundled-solid");
        auto *brokenSolidRow = h.item("effectRow-user-solid");
        auto *bundledSolidExport = h.item("effectExport-bundled-solid");
        auto *brokenSolidSelect = h.item("effectSelect-user-solid");
        auto *brokenSolidExport = h.item("effectExport-user-solid");
        auto *brokenSolidDelete = h.item("effectDelete-user-solid");
        QVERIFY(bundledSolidRow && brokenSolidRow && bundledSolidExport
                && brokenSolidSelect && brokenSolidExport && brokenSolidDelete);
        QVERIFY(bundledSolidRow->property("isActive").toBool());
        QVERIFY(!brokenSolidRow->property("isActive").toBool());
        QVERIFY(bundledSolidExport->isVisible());
        QVERIFY(!brokenSolidSelect->isEnabled());
        QVERIFY(!brokenSolidExport->isVisible());
        QVERIFY(brokenSolidDelete->isVisible() && brokenSolidDelete->isEnabled());

        // Selecting a broken effect is impossible by mouse and by keyboard.
        const QPoint brokenSelectPt = brokenSolidSelect->mapToScene(
            brokenSolidSelect->boundingRect().center()).toPoint();
        QTest::mouseClick(h.window, Qt::LeftButton, Qt::NoModifier, brokenSelectPt);
        int brokenIdx = -1;
        for (int i = 0; i < h.client->effects().size(); ++i) {
            const auto entry = h.client->effects().at(i).toMap();
            if (entry.value("id").toString() == "broken_user" && entry.value("user").toBool()) {
                brokenIdx = i;
                break;
            }
        }
        QVERIFY(brokenIdx >= 0);
        effectList->setProperty("currentIndex", brokenIdx);
        effectList->forceActiveFocus();
        QTest::keyClick(h.window, Qt::Key_Return);
        QTest::keyClick(h.window, Qt::Key_E);
        QVERIFY(!dialog->property("visible").toBool());
        QCOMPARE(h.client->effect().value("id").toString(), QString("solid"));
        // Tab from effectList reaches the broken user effect's Delete button.
        QTest::keyClick(h.window, Qt::Key_Tab);
        auto *brokenDeleteBtn = h.item("effectDelete-user-broken_user");
        QVERIFY(brokenDeleteBtn && brokenDeleteBtn->isVisible() && brokenDeleteBtn->isEnabled());
        QTRY_VERIFY(brokenDeleteBtn->hasActiveFocus());
        QTest::keyClick(h.window, Qt::Key_Return);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("delete-confirm"));
        QTest::keyClick(h.window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // Delete cancel leaves custom_a intact; Delete confirm removes it immediately.
        h.clickItem("effectDelete-user-custom_a");
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("delete-confirm"));
        QTRY_VERIFY(h.item("effectDialogCancel")->hasActiveFocus());
        QTest::keyClick(h.window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(QFileInfo::exists(h.userEffectsDir + "/custom_a.qml"));

        h.clickItem("effectDelete-user-custom_a");
        QTRY_VERIFY(dialog->property("opened").toBool());
        h.clickItem("effectDeleteConfirm");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(h.findCatalogEntry("custom_a", true).isEmpty());
        QVERIFY(!QFileInfo::exists(h.userEffectsDir + "/custom_a.qml"));

        // Delete broken user "solid" by mouse while bundled "solid" is active:
        // only the user copy is removed; bundled "solid" stays healthy and active.
        h.clickItem("effectDelete-user-solid");
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("delete-confirm"));
        h.clickItem("effectDeleteConfirm");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(h.findCatalogEntry("solid", true).isEmpty());
        QVERIFY(!h.findCatalogEntry("solid", false).isEmpty());
        QVERIFY(!QFileInfo::exists(h.userEffectsDir + "/solid.qml"));
        QCOMPARE(h.client->effect().value("id").toString(), QString("solid"));

        // Delete broken_user by keyboard (Delete key on effectList -> Cancel focused -> Tab -> Delete).
        brokenIdx = -1;
        for (int i = 0; i < h.client->effects().size(); ++i) {
            const auto entry = h.client->effects().at(i).toMap();
            if (entry.value("id").toString() == "broken_user" && entry.value("user").toBool()) {
                brokenIdx = i;
                break;
            }
        }
        QVERIFY(brokenIdx >= 0);
        effectList->setProperty("currentIndex", brokenIdx);
        effectList->forceActiveFocus();
        QTest::keyClick(h.window, Qt::Key_Delete);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("delete-confirm"));
        QTRY_VERIFY(h.item("effectDialogCancel")->hasActiveFocus());
        QTest::keyClick(h.window, Qt::Key_Tab);
        QTRY_VERIFY(h.item("effectDeleteConfirm")->hasActiveFocus());
        QTest::keyClick(h.window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(h.findCatalogEntry("broken_user", true).isEmpty());
        QVERIFY(!QFileInfo::exists(h.userEffectsDir + "/broken_user.qml"));

        // Deleting the active user effect explains that another effect must be selected first.
        const QString activePath = h.workDir + "/active_fx.qml";
        writeBytes(activePath, makeEffect("Active User", "#00ffaa"));
        h.pickImport(QUrl::fromLocalFile(activePath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        h.clickItem("effectImportTrustConfirm");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!h.findCatalogEntry("active_fx", true).isEmpty());

        h.client->selectEffect("active_fx");
        QTRY_COMPARE(h.client->effect().value("id").toString(), QString("active_fx"));

        h.clickItem("effectDelete-user-active_fx");
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("delete-active"));
        QVERIFY(!h.item("effectDeleteConfirm")->isVisible());
        QVERIFY(h.item("effectDialogMessage")->property("text").toString().contains("select another"));
        QTRY_VERIFY(h.item("effectDialogClose")->hasActiveFocus());
        QTest::keyClick(h.window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(QFileInfo::exists(h.userEffectsDir + "/active_fx.qml"));

        // Daemon active-effect refusal race: inactive when opened, activated externally before confirm.
        h.client->selectEffect("rainbow");
        QTRY_COMPARE(h.client->effect().value("id").toString(), QString("rainbow"));
        h.clickItem("effectDelete-user-active_fx");
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("delete-confirm"));
        QVERIFY(!rpcCall(h.control, "effect.set", {{"id", "active_fx"}}).contains("error"));
        h.clickItem("effectDeleteConfirm");
        QTRY_COMPARE(dialog->property("mode").toString(), QString("delete-active"));
        QVERIFY(h.item("effectDialogMessage")->property("text").toString().contains("select another"));
        QVERIFY(QFileInfo::exists(h.userEffectsDir + "/active_fx.qml"));
        h.clickItem("effectDialogClose");
        QTRY_VERIFY(!dialog->property("visible").toBool());

        h.verifyNoWarnings();
    }

    void compactLayoutAndKeyboardOnlyImport()
    {
        WindowHarness h;
        h.prepareDirs();
        h.start(60000, "rainbow");

        h.window->resize(640, 460);
        QTRY_VERIFY(h.window->property("compact").toBool());
        QQuickItem *importBtn = h.item("importEffectButton");
        QObject *importPicker = h.obj("importEffectFileDialog");
        QObject *dialog = h.obj("effectFileDialog");
        QQuickItem *effectList = h.item("effectList");
        QVERIFY(importBtn && importPicker && dialog && effectList);

        // Import button is visible in compact layout under the Effects tab.
        QTRY_VERIFY(importBtn->isVisible() && importBtn->isEnabled());

        // Keyboard activation via focused Import button opens the file picker.
        importBtn->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(importBtn->hasActiveFocus());
        QTest::keyClick(h.window, Qt::Key_Return);
        QTRY_VERIFY(importPicker->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(importPicker, "close"));
        QTRY_VERIFY(!importPicker->property("visible").toBool());

        // Ctrl+I from another compact tab switches to Effects and opens the file picker.
        h.window->setProperty("compactTab", QString("devices"));
        QTRY_COMPARE(h.window->property("compactTab").toString(), QString("devices"));
        QTest::keyClick(h.window, Qt::Key_I, Qt::ControlModifier);
        QTRY_COMPARE(h.window->property("compactTab").toString(), QString("effects"));
        QTRY_VERIFY(importPicker->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(importPicker, "close"));
        QTRY_VERIFY(!importPicker->property("visible").toBool());

        // Complete the keyboard-only import: drive picked file -> Tab from Cancel to Import -> Enter.
        const QString path = h.workDir + "/compact_fx.qml";
        writeBytes(path, makeEffect("Compact FX", "#8844cc"));
        h.pickImport(QUrl::fromLocalFile(path));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTRY_VERIFY(h.item("effectDialogCancel")->hasActiveFocus());
        // Window shortcuts like Q and ? must stay disabled while the dialog is open.
        QTest::keyClick(h.window, Qt::Key_Question, Qt::ShiftModifier);
        QVERIFY(!h.window->property("helpVisible").toBool());

        QTest::keyClick(h.window, Qt::Key_Tab);
        QTRY_VERIFY(h.item("effectImportTrustConfirm")->hasActiveFocus());
        QTest::keyClick(h.window, Qt::Key_Return);

        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!h.findCatalogEntry("compact_fx", true).isEmpty());
        QCOMPARE(h.client->effect().value("id").toString(), QString("rainbow"));
        QTRY_VERIFY(effectList->hasActiveFocus());
        auto *row = h.item("effectRow-user-compact_fx");
        QVERIFY(row && row->property("isImported").toBool());

        h.verifyNoWarnings();
    }

    void disconnectAndLateReplySafety()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString sockPath = root.filePath("late.sock");
        const QString configDir = root.filePath("config");
        QVERIFY(QDir().mkpath(configDir + "/theme"));
        writeBytes(configDir + "/theme/colors.toml", "mode = \"dark\"\naccent = \"#7aa2f7\"\n");

        QLocalServer server;
        QVERIFY(server.listen(sockPath));

        Theme theme(configDir, nullptr, "/nonexistent/hyprctl");
        Translator translator(configDir + "/language", ":/i18n");
        DaemonClient client(sockPath);
        client.startMonitoring(60000);

        QTRY_VERIFY(server.hasPendingConnections());
        QLocalSocket *peer = server.nextPendingConnection();
        QVERIFY(peer);

        QQmlApplicationEngine engine;
        QList<QQmlError> warnings;
        connect(&engine, &QQmlEngine::warnings, this,
                [&](const QList<QQmlError> &errors) { warnings.append(errors); });
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);

        const QJsonArray fakeEffects{
            QJsonObject{{"id", "user_fx"}, {"name", "User FX"}, {"description", ""},
                        {"parameters", QJsonArray{}}, {"error", ""}, {"path", "/tmp/user_fx.qml"},
                        {"user", true}}
        };
        auto drainUntil = [&](const QString &wantedMethod) -> QJsonValue {
            QElapsedTimer timer;
            timer.start();
            while (timer.elapsed() < 5000) {
                while (peer->canReadLine()) {
                    const auto req = QJsonDocument::fromJson(peer->readLine()).object();
                    const QString method = req.value("method").toString();
                    const QJsonValue id = req.value("id");
                    if (method == wantedMethod) {
                        return id;
                    }
                    QJsonValue res = QJsonObject{};
                    if (method == "effects.list") {
                        res = fakeEffects;
                    } else if (method == "effect.get") {
                        res = QJsonObject{{"id", "solid"}, {"parameters", QJsonArray{}}};
                    } else if (method == "status") {
                        res = QJsonObject{{"version", "0.1.0"}, {"protocol", 1}, {"pid", 1},
                                          {"uptimeSeconds", 1}, {"effect", "solid"}};
                    } else if (method == "devices.list") {
                        res = QJsonArray{};
                    }
                    peer->write(QJsonDocument(QJsonObject{{"id", id}, {"result", res}})
                                    .toJson(QJsonDocument::Compact) + '\n');
                }
                QTest::qWait(1);
            }
            return {};
        };

        QTRY_VERIFY(client.connected());
        QVERIFY(!drainUntil("color.get").isUndefined());
        QTRY_COMPARE(client.effects().size(), 1);

        QObject *dialogs = findObject(window, "effectDialogs");
        QObject *dialog = findObject(window, "effectFileDialog");
        QVERIFY(dialogs && dialog);

        // 1. Close dialog while effects.import is in flight; late effect_exists must not reopen it.
        const QString srcPath = root.filePath("late_fx.qml");
        writeBytes(srcPath, makeEffect("Late FX", "#336699"));
        QVERIFY(QMetaObject::invokeMethod(dialogs, "handleImportFilePicked",
                                          Q_ARG(QVariant, QVariant::fromValue(QUrl::fromLocalFile(srcPath)))));
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *confirm = findItem(window->contentItem(), "effectImportTrustConfirm");
        QVERIFY(confirm);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          confirm->mapToScene(confirm->boundingRect().center()).toPoint());
        const QJsonValue importId = drainUntil("effects.import");
        QVERIFY(!importId.isUndefined());
        QVERIFY(client.effectFileBusy());

        // Close dialog before daemon replies.
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(!client.effectFileBusy());

        // Late error arrives: must be ignored without reopening dialog or crashing.
        peer->write(QJsonDocument(QJsonObject{
                        {"id", importId},
                        {"error", QJsonObject{{"code", "effect_exists"}, {"message", "exists"}}}
                    }).toJson(QJsonDocument::Compact) + '\n');
        // Send a ping so we can wait deterministically until readReplies processed the late reply.
        bool pinged = false;
        client.request("ping", {}, [&](const QJsonObject &, const QString &) { pinged = true; });
        const QJsonValue pingId = drainUntil("ping");
        QVERIFY(!pingId.isUndefined());
        peer->write(QJsonDocument(QJsonObject{{"id", pingId}, {"result", QJsonObject{}}})
                        .toJson(QJsonDocument::Compact) + '\n');
        QTRY_VERIFY(pinged);
        QVERIFY(!dialog->property("visible").toBool());
        QVERIFY(!client.effectFileBusy());

        // 2. Late export reply after cancellation must not write the destination file.
        const QString cancelledOut = root.filePath("cancelled_out.qml");
        QVariant prepared;
        QVERIFY(QMetaObject::invokeMethod(dialogs, "prepareExportPicker",
                                          Q_RETURN_ARG(QVariant, prepared),
                                          Q_ARG(QVariant, client.effects().first())));
        QVERIFY(QMetaObject::invokeMethod(dialogs, "handleExportFilePicked",
                                          Q_ARG(QVariant, QVariant::fromValue(QUrl::fromLocalFile(cancelledOut)))));
        const QJsonValue exportId = drainUntil("effects.export");
        QVERIFY(!exportId.isUndefined());
        client.cancelEffectOperation();
        QVERIFY(!client.effectFileBusy());
        peer->write(QJsonDocument(QJsonObject{
                        {"id", exportId},
                        {"result", QJsonObject{
                            {"id", "user_fx"},
                            {"data", QString::fromLatin1(makeEffect("Late").toBase64())}
                        }}
                    }).toJson(QJsonDocument::Compact) + '\n');
        pinged = false;
        client.request("ping", {}, [&](const QJsonObject &, const QString &) { pinged = true; });
        const QJsonValue ping2 = drainUntil("ping");
        QVERIFY(!ping2.isUndefined());
        peer->write(QJsonDocument(QJsonObject{{"id", ping2}, {"result", QJsonObject{}}})
                        .toJson(QJsonDocument::Compact) + '\n');
        QTRY_VERIFY(pinged);
        QVERIFY(!QFileInfo::exists(cancelledOut));
        QVERIFY(!dialog->property("visible").toBool());

        // 3. Daemon disconnect while delete is in flight closes dialog and clears busy state.
        QVERIFY(QMetaObject::invokeMethod(dialogs, "openDeleteDialog",
                                          Q_ARG(QVariant, client.effects().first())));
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *delBtn = findItem(window->contentItem(), "effectDeleteConfirm");
        QVERIFY(delBtn);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          delBtn->mapToScene(delBtn->boundingRect().center()).toPoint());
        const QJsonValue deleteId = drainUntil("effects.delete");
        QVERIFY(!deleteId.isUndefined());
        QVERIFY(client.effectFileBusy());

        peer->disconnectFromServer();
        server.close();
        QTRY_VERIFY(!client.connected());
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(!client.effectFileBusy());

        QVERIFY(warnings.isEmpty());
    }

    void importExportFileUrlHostValidation()
    {
        WindowHarness h;
        h.prepareDirs();
        h.start(60000, "rainbow");

        QObject *dialog = h.obj("effectFileDialog");
        QVERIFY(dialog);
        const auto solidEntry = h.findCatalogEntry("solid", false);
        QVERIFY(!solidEntry.isEmpty());

        const QString srcDir = h.workDir + "/host #1 café";
        const QString srcPath = srcDir + "/local_host_fx.qml";
        const QByteArray fxBytes = makeEffect("Localhost FX", "#3399ff");
        writeBytes(srcPath, fxBytes);

        // File URLs with non-empty, non-localhost hosts (and ports/userinfo) must be rejected.
        const QList<QUrl> rejectedUrls{
            QUrl("file://tmp/x.qml"),
            QUrl("file://example.com/tmp/x.qml"),
            QUrl("file://127.0.0.1/tmp/x.qml"),
            QUrl("file://localhost:8080" + srcPath),
            QUrl("file://user@localhost" + srcPath),
            QUrl("https://example.com/remote.qml")
        };
        for (const QUrl &badUrl : rejectedUrls) {
            h.pickImport(badUrl);
            QTRY_VERIFY(dialog->property("opened").toBool());
            QCOMPARE(dialog->property("mode").toString(), QString("import-error"));
            QVERIFY(h.item("effectDialogError")->property("text").toString().contains("local files"));
            h.clickItem("effectDialogClose");
            QTRY_VERIFY(!dialog->property("visible").toBool());

            h.pickExport(solidEntry, badUrl);
            QTRY_VERIFY(dialog->property("opened").toBool());
            QCOMPARE(dialog->property("mode").toString(), QString("export-error"));
            QVERIFY(h.item("effectDialogError")->property("text").toString().contains("local files"));
            h.clickItem("effectDialogClose");
            QTRY_VERIFY(!dialog->property("visible").toBool());
        }

        // file://localhost/... maps to the local path for import (including special characters).
        QUrl localhostImportUrl = QUrl::fromLocalFile(srcPath);
        localhostImportUrl.setHost(QStringLiteral("localhost"));
        h.pickImport(localhostImportUrl);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("import-trust"));
        h.clickItem("effectImportTrustConfirm");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!h.findCatalogEntry("local_host_fx", true).isEmpty());
        QCOMPARE(readBytes(h.userEffectsDir + "/local_host_fx.qml"), fxBytes);

        // Uppercase LOCALHOST host also works for import.
        const QString upperPath = h.workDir + "/upper_host_fx.qml";
        const QByteArray upperBytes = makeEffect("Upper Host FX", "#55cc22");
        writeBytes(upperPath, upperBytes);
        QUrl upperHostUrl = QUrl::fromLocalFile(upperPath);
        upperHostUrl.setHost(QStringLiteral("LOCALHOST"));
        h.pickImport(upperHostUrl);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("import-trust"));
        h.clickItem("effectImportTrustConfirm");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!h.findCatalogEntry("upper_host_fx", true).isEmpty());

        // file://localhost/... maps to the local path for export.
        const auto importedEntry = h.findCatalogEntry("local_host_fx", true);
        QVERIFY(!importedEntry.isEmpty());
        const QString outPath = srcDir + "/exported_localhost.qml";
        QUrl localhostExportUrl = QUrl::fromLocalFile(outPath);
        localhostExportUrl.setHost(QStringLiteral("localhost"));
        h.pickExport(importedEntry, localhostExportUrl);
        QTRY_COMPARE(readBytes(outPath), fxBytes);
        QVERIFY(!dialog->property("visible").toBool());

        h.verifyNoWarnings();
    }

    void untrustedDisplayTextAndTrustWarningGeometryAtMinSize()
    {
        WindowHarness h;
        h.prepareDirs();
        h.start(60000, "rainbow");

        h.window->resize(640, 460);
        QTRY_COMPARE(h.window->width(), 640);
        QTRY_COMPARE(h.window->height(), 460);
        QTRY_VERIFY(h.window->property("compact").toBool());

        QObject *dialog = h.obj("effectFileDialog");
        QVERIFY(dialog);
        const QRectF windowBounds(0, 0, 640, 460);
        const QChar repl(QChar::ReplacementCharacter);

        auto verifyInsideWindow = [&](const QString &name) -> QRectF {
            QQuickItem *it = h.item(name);
            if (!it || !it->isVisible()) {
                return {};
            }
            return it->mapRectToScene(it->boundingRect());
        };
        auto assertFullyInside = [&](const QString &name, QRectF *out = nullptr) {
            QRectF r;
            QTRY_VERIFY2(!(r = verifyInsideWindow(name)).isEmpty(), qPrintable("Not visible: " + name));
            QVERIFY2(windowBounds.contains(r),
                     qPrintable(QString("%1 rect (%2,%3 %4x%5) outside 640x460")
                                    .arg(name).arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height())));
            if (out) {
                *out = r;
            }
        };

        // 1. Filename with 40 newlines at 640x460: warning and both buttons stay fully inside window.
        const QString newlineFileName = QStringLiteral("a") + QString(40, QLatin1Char('\n'))
            + QStringLiteral("b.qml");
        const QString newlinePath = h.workDir + "/" + newlineFileName;
        const QByteArray newlineFxBytes = makeEffect("From Newlines", "#44cc88");
        writeBytes(newlinePath, newlineFxBytes);

        h.pickImport(QUrl::fromLocalFile(newlinePath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("import-trust"));
        QTRY_VERIFY(h.item("effectDialogCancel")->hasActiveFocus());

        const QString shownNewlineSubject = h.item("effectDialogSubject")->property("text").toString();
        QVERIFY(!shownNewlineSubject.contains(QLatin1Char('\n')));
        QVERIFY(shownNewlineSubject.contains(repl));

        QRectF warnRect1, cancelRect1, importRect1;
        assertFullyInside("effectTrustWarning", &warnRect1);
        assertFullyInside("effectDialogCancel", &cancelRect1);
        assertFullyInside("effectImportTrustConfirm", &importRect1);
        QVERIFY(warnRect1.bottom() <= cancelRect1.top());
        QVERIFY(warnRect1.bottom() <= importRect1.top());

        // Real file bytes were read from the unsanitized path and can be imported after rename.
        QTest::keyClick(h.window, Qt::Key_Tab);
        QTRY_VERIFY(h.item("effectImportTrustConfirm")->hasActiveFocus());
        QTest::keyClick(h.window, Qt::Key_Return);
        QTRY_COMPARE(dialog->property("mode").toString(), QString("import-id"));
        h.item("effectImportIdField")->setProperty("text", QString("from_newlines"));
        QTest::keyClick(h.window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!h.findCatalogEntry("from_newlines", true).isEmpty());
        QCOMPARE(readBytes(h.userEffectsDir + "/from_newlines.qml"), newlineFxBytes);

        // 2. 251-character base name (+ ".qml" = 255 bytes) at 640x460: warning and buttons fit.
        const QString longName = QString(251, QLatin1Char('a')) + QStringLiteral(".qml");
        const QString longPath = h.workDir + "/" + longName;
        writeBytes(longPath, makeEffect("Long Name", "#aa8844"));

        h.pickImport(QUrl::fromLocalFile(longPath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("import-trust"));
        QTRY_VERIFY(h.item("effectDialogCancel")->hasActiveFocus());

        QRectF warnRect2, cancelRect2, importRect2;
        assertFullyInside("effectTrustWarning", &warnRect2);
        assertFullyInside("effectDialogCancel", &cancelRect2);
        assertFullyInside("effectImportTrustConfirm", &importRect2);
        QVERIFY(warnRect2.bottom() <= cancelRect2.top());
        QVERIFY(warnRect2.bottom() <= importRect2.top());
        QVERIFY(h.item("effectDialogSubject")->height() <= 60);

        QTest::keyClick(h.window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // 3. Error dialog with newlines + bidi + separators in path sanitizes subject & error and fits.
        const QString evilDir = h.workDir + "/" + QStringLiteral("dir")
            + QString(12, QLatin1Char('\n')) + QChar(0x202E) + QChar(0x2028) + QStringLiteral("end");
        QVERIFY(QDir().mkpath(evilDir));
        h.pickImport(QUrl::fromLocalFile(evilDir));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("import-error"));
        const QString errSubject = h.item("effectDialogSubject")->property("text").toString();
        const QString errText = h.item("effectDialogError")->property("text").toString();
        for (const QString &shown : {errSubject, errText}) {
            QVERIFY(!shown.contains(QLatin1Char('\n')));
            QVERIFY(!shown.contains(QChar(0x202E)));
            QVERIFY(!shown.contains(QChar(0x2028)));
            QVERIFY(shown.contains(repl));
        }
        assertFullyInside("effectDialogClose");
        h.clickItem("effectDialogClose");
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // 4. Effect name with control chars, bidi RLO, and line/paragraph separators is sanitized
        // in both the list row and the delete dialog while deleting the real effect ID.
        const QString trickyEffectPath = h.workDir + "/tricky_name.qml";
        const QByteArray trickySource =
            "import QtQuick\n"
            "Item {\n"
            "    readonly property string name: \"Evil\\n\\t\\u202e\\u2028\\u2029Name\"\n"
            "    Rectangle { anchors.fill: parent; color: \"#cc2244\" }\n"
            "}\n";
        writeBytes(trickyEffectPath, trickySource);
        h.pickImport(QUrl::fromLocalFile(trickyEffectPath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        h.clickItem("effectImportTrustConfirm");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!h.findCatalogEntry("tricky_name", true).isEmpty());

        auto *rowName = h.item("effectName-tricky_name");
        QVERIFY(rowName);
        const QString expectedSanitizedName =
            QStringLiteral("Evil") + QString(5, repl) + QStringLiteral("Name");
        QCOMPARE(rowName->property("text").toString(), expectedSanitizedName);

        // Export overwrite prompt on a path containing newline + bidi sanitizes subject & message
        // while replacing the real unsanitized path on disk.
        const QString trickyExportPath = h.workDir + "/"
            + QStringLiteral("ex\n") + QChar(0x202E) + QStringLiteral("out.qml");
        writeBytes(trickyExportPath, "prior");
        h.pickExport(h.findCatalogEntry("tricky_name", true), QUrl::fromLocalFile(trickyExportPath));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("export-overwrite"));
        const QString overwriteSubj = h.item("effectDialogSubject")->property("text").toString();
        const QString overwriteMsg = h.item("effectDialogMessage")->property("text").toString();
        for (const QString &shown : {overwriteSubj, overwriteMsg}) {
            QVERIFY(!shown.contains(QLatin1Char('\n')));
            QVERIFY(!shown.contains(QChar(0x202E)));
            QVERIFY(shown.contains(repl));
        }
        assertFullyInside("effectDialogCancel");
        assertFullyInside("effectExportReplace");
        h.clickItem("effectExportReplace");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(readBytes(trickyExportPath), trickySource);

        // Delete dialog shows sanitized effect name and deletes the real ID.
        h.clickItem("effectDelete-user-tricky_name");
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("mode").toString(), QString("delete-confirm"));
        QVERIFY(h.item("effectDialogSubject")->property("text").toString().contains(expectedSanitizedName));
        assertFullyInside("effectDialogCancel");
        assertFullyInside("effectDeleteConfirm");
        h.clickItem("effectDeleteConfirm");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(h.findCatalogEntry("tricky_name", true).isEmpty());

        h.verifyNoWarnings();
    }

    void catalogRefreshPreservesRowActionFocus()
    {
        WindowHarness h;
        h.prepareDirs();
        writeBytes(h.userEffectsDir + "/row_fx.qml", makeEffect("Row FX", "#557799"));
        // Short poll interval so imports/deletes from a second client refresh the list automatically.
        h.start(50, "rainbow");

        QQuickItem *effectList = h.item("effectList");
        QObject *exportPicker = h.obj("exportEffectFileDialog");
        QVERIFY(effectList && exportPicker);

        int rowIdx = -1;
        for (int i = 0; i < h.client->effects().size(); ++i) {
            const auto entry = h.client->effects().at(i).toMap();
            if (entry.value("id").toString() == "row_fx" && entry.value("user").toBool()) {
                rowIdx = i;
                break;
            }
        }
        QVERIFY(rowIdx >= 0);

        // Focus row_fx's Export button via keyboard Tab from the effect list.
        effectList->setProperty("currentIndex", rowIdx);
        effectList->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(effectList->hasActiveFocus());
        QTest::keyClick(h.window, Qt::Key_Tab);
        QPointer<QQuickItem> oldExportBtn = h.item("effectExport-user-row_fx");
        QVERIFY(oldExportBtn);
        QTRY_VERIFY(oldExportBtn->hasActiveFocus());
        QCOMPARE(h.window->activeFocusItem(), oldExportBtn.data());

        // Second client imports another effect that sorts before row_fx, refreshing and shifting the list.
        const auto ext1 = rpcCall(h.control, "effects.import", {
            {"id", "aaa_external_1"},
            {"data", QString::fromLatin1(makeEffect("AAA External 1", "#118844").toBase64())},
            {"trust", true}
        });
        QVERIFY2(!ext1.contains("error"), qPrintable(QJsonDocument(ext1).toJson()));
        QTRY_VERIFY(!h.findCatalogEntry("aaa_external_1", true).isEmpty());

        // Focus must stay on row_fx's recreated Export button, NOT drop to effectList.
        QTRY_VERIFY(h.item("effectExport-user-row_fx")
                    && h.item("effectExport-user-row_fx")->hasActiveFocus());
        QVERIFY(oldExportBtn.isNull() || oldExportBtn.data() != h.item("effectExport-user-row_fx"));
        QCOMPARE(h.window->activeFocusItem(), h.item("effectExport-user-row_fx"));
        QVERIFY(h.window->activeFocusItem() != effectList);

        // Pressing Enter activates Export (not applying row_fx as the active effect).
        QTest::keyClick(h.window, Qt::Key_Return);
        QTRY_VERIFY(exportPicker->property("visible").toBool());
        QCOMPARE(h.client->effect().value("id").toString(), QString("rainbow"));
        QVERIFY(QMetaObject::invokeMethod(exportPicker, "close"));
        QTRY_VERIFY(!exportPicker->property("visible").toBool());
        // Closing the fallback FileDialog window offscreen leaves the main window inactive until reactivated.
        h.window->requestActivate();
        QTRY_VERIFY(h.window->isActive());

        // Move focus to row_fx's Delete button, then import another effect from the second client.
        auto *delBtn = h.item("effectDelete-user-row_fx");
        QVERIFY(delBtn && delBtn->isVisible() && delBtn->isEnabled());
        delBtn->forceActiveFocus(Qt::TabFocusReason);
        QTRY_COMPARE(h.window->activeFocusItem(), delBtn);

        const auto ext2 = rpcCall(h.control, "effects.import", {
            {"id", "aaa_external_2"},
            {"data", QString::fromLatin1(makeEffect("AAA External 2", "#229955").toBase64())},
            {"trust", true}
        });
        QVERIFY2(!ext2.contains("error"), qPrintable(QJsonDocument(ext2).toJson()));
        QTRY_VERIFY(!h.findCatalogEntry("aaa_external_2", true).isEmpty());

        QTRY_VERIFY(h.item("effectDelete-user-row_fx")
                    && h.item("effectDelete-user-row_fx")->hasActiveFocus());
        QCOMPARE(h.window->activeFocusItem(), h.item("effectDelete-user-row_fx"));

        // If the second client deletes row_fx while its Delete button has focus, focus falls back to the list.
        const auto delReply = rpcCall(h.control, "effects.delete", {{"id", "row_fx"}});
        QVERIFY2(!delReply.contains("error"), qPrintable(QJsonDocument(delReply).toJson()));
        QTRY_VERIFY(h.findCatalogEntry("row_fx", true).isEmpty());
        QTRY_VERIFY(effectList->hasActiveFocus());
        QQuickItem *currentRow = effectList->property("currentItem").value<QQuickItem *>();
        QVERIFY(h.window->activeFocusItem() == effectList
                || h.window->activeFocusItem() == currentRow);

        h.verifyNoWarnings();
    }
};

int runEffectWindowTests(int argc, char **argv)
{
    EffectWindowTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "effect_window_tests.moc"
