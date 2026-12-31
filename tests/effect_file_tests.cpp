#include "audiosource.h"
#include "cli.h"
#include "daemon.h"
#include "effectfiles.h"
#include "effectrenderer.h"
#include "hostconfig.h"
#include "screensource.h"
#include "virtualenumerator.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QQmlEngine>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>
#include <fcntl.h>
#include <pty.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

class SideEffectProbe : public QObject
{
    Q_OBJECT
public:
    static inline int *counter = nullptr;
    Q_INVOKABLE void record()
    {
        if (counter) {
            ++(*counter);
        }
    }
};

namespace {

class CountingAudioSource final : public AudioSource
{
public:
    struct Counters {
        int starts = 0;
        int stops = 0;
    };
    explicit CountingAudioSource(std::shared_ptr<Counters> counters)
        : m_counters(std::move(counters)) {}
    bool start(Callback, QString *) override
    {
        ++m_counters->starts;
        return true;
    }
    void stop() override { ++m_counters->stops; }
    Status status() const override { return {State::Streaming, {}}; }
private:
    std::shared_ptr<Counters> m_counters;
};

class CountingScreenSource final : public ScreenSource
{
public:
    struct Counters {
        int starts = 0;
        int stops = 0;
    };
    explicit CountingScreenSource(std::shared_ptr<Counters> counters)
        : m_counters(std::move(counters)) {}
    bool start(Callback, QString *) override
    {
        ++m_counters->starts;
        return true;
    }
    void stop() override { ++m_counters->stops; }
    Status status() const override { return {State::Streaming, {}}; }
private:
    std::shared_ptr<Counters> m_counters;
};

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

QJsonObject rpc(QLocalSocket &socket, const QString &method, const QJsonObject &params = {})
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

QByteArray simpleEffect(const QString &name, const QString &color = "#112233")
{
    return QString(
               "import QtQuick\n"
               "Item {\n"
               "    readonly property string name: \"%1\"\n"
               "    Rectangle { anchors.fill: parent; color: \"%2\" }\n"
               "}\n")
        .arg(name, color)
        .toUtf8();
}

QByteArray probeEffect(const QString &name, const QString &color = "#00cc44")
{
    return QString(
               "import QtQuick\n"
               "import Omaneon.TestProbe 1.0\n"
               "Item {\n"
               "    readonly property string name: \"%1\"\n"
               "    Component.onCompleted: Probe.record()\n"
               "    Rectangle { anchors.fill: parent; color: \"%2\" }\n"
               "}\n")
        .arg(name, color)
        .toUtf8();
}

struct CliRunResult {
    int exitCode = -1;
    QByteArray out;
    QByteArray err;
};

CliRunResult runCliBinary(const QString &binary, const QString &runtimeDir, const QStringList &args)
{
    QProcess p;
    auto e = QProcessEnvironment::systemEnvironment();
    e.insert("XDG_RUNTIME_DIR", runtimeDir);
    p.setProcessEnvironment(e);
    p.start(binary, args);
    QElapsedTimer timer;
    timer.start();
    while (p.state() != QProcess::NotRunning && timer.elapsed() < 8000) {
        QTest::qWait(5);
    }
    if (p.state() != QProcess::NotRunning) {
        p.kill();
        p.waitForFinished(2000);
        return {-1, p.readAllStandardOutput(), p.readAllStandardError()};
    }
    return {p.exitCode(), p.readAllStandardOutput(), p.readAllStandardError()};
}

struct PtyRunResult {
    int exitCode = -1;
    QByteArray output;
};

PtyRunResult runInPty(const QString &binary, const QStringList &args,
                      const QMap<QString, QString> &envOverrides,
                      const QByteArray &inputAfterPrompt)
{
    PtyRunResult result;
    int master = -1;
    int slave = -1;
    if (::openpty(&master, &slave, nullptr, nullptr, nullptr) != 0) {
        return result;
    }
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::close(master);
        ::setsid();
        ::ioctl(slave, TIOCSCTTY, 0);
        ::dup2(slave, STDIN_FILENO);
        ::dup2(slave, STDOUT_FILENO);
        ::dup2(slave, STDERR_FILENO);
        if (slave > STDERR_FILENO) {
            ::close(slave);
        }
        for (auto it = envOverrides.cbegin(); it != envOverrides.cend(); ++it) {
            ::setenv(it.key().toUtf8().constData(), it.value().toUtf8().constData(), 1);
        }
        QList<QByteArray> storage;
        storage.append(QFile::encodeName(binary));
        for (const auto &arg : args) {
            storage.append(arg.toLocal8Bit());
        }
        QList<char *> argv;
        for (auto &item : storage) {
            argv.append(item.data());
        }
        argv.append(nullptr);
        ::execv(storage.first().constData(), argv.data());
        ::_exit(127);
    }
    ::close(slave);
    if (pid < 0) {
        ::close(master);
        return result;
    }
    const int flags = ::fcntl(master, F_GETFL, 0);
    ::fcntl(master, F_SETFL, flags | O_NONBLOCK);
    bool sent = false;
    int status = 0;
    bool exited = false;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 8000) {
        char buf[1024];
        const ssize_t n = ::read(master, buf, sizeof(buf));
        if (n > 0) {
            result.output.append(buf, int(n));
            if (!sent && result.output.contains("[y/N]")) {
                sent = true;
                const ssize_t written = ::write(master, inputAfterPrompt.constData(),
                                                size_t(inputAfterPrompt.size()));
                Q_UNUSED(written);
            }
        }
        if (!exited) {
            const pid_t w = ::waitpid(pid, &status, WNOHANG);
            if (w == pid) {
                exited = true;
            }
        } else if (n <= 0) {
            break;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QTest::qWait(5);
    }
    if (!exited) {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, &status, 0);
    }
    ::close(master);
    if (WIFEXITED(status)) {
        result.exitCode = WEXITSTATUS(status);
    }
    return result;
}

struct EnvGuard {
    QMap<QByteArray, QByteArray> saved;
    void save(const QByteArray &key)
    {
        if (!saved.contains(key)) {
            saved.insert(key, qgetenv(key.constData()));
        }
    }
    void set(const QByteArray &key, const QByteArray &value)
    {
        save(key);
        qputenv(key.constData(), value);
    }
    void unset(const QByteArray &key)
    {
        save(key);
        qunsetenv(key.constData());
    }
    ~EnvGuard()
    {
        for (auto it = saved.cbegin(); it != saved.cend(); ++it) {
            if (it.value().isNull()) {
                qunsetenv(it.key().constData());
            } else {
                qputenv(it.key().constData(), it.value());
            }
        }
    }
};
} // namespace

class EffectFileTests : public QObject
{
    Q_OBJECT
    int m_probeCalls = 0;
    QTemporaryDir m_root;
    QString m_configDir;
    QByteArray m_prevConfig;
    QByteArray m_prevEffects;
    QByteArray m_prevXdg;

    QString freshSubdir(const QString &prefix)
    {
        const QString dir = m_root.filePath(prefix + '-' + QUuid::createUuid().toString(QUuid::Id128));
        QDir().mkpath(dir);
        return dir;
    }

    QString binaryPath() const
    {
        return QFINDTESTDATA("../build/omaneon");
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_root.isValid());
        SideEffectProbe::counter = &m_probeCalls;
        qmlRegisterSingletonType<SideEffectProbe>("Omaneon.TestProbe", 1, 0, "Probe",
            [](QQmlEngine *, QJSEngine *) -> QObject * { return new SideEffectProbe(); });
    }

    void init()
    {
        m_probeCalls = 0;
        m_prevConfig = qgetenv("OMANEON_CONFIG_DIR");
        m_prevEffects = qgetenv("OMANEON_EFFECT_PATH");
        m_prevXdg = qgetenv("XDG_CONFIG_HOME");
        m_configDir = freshSubdir("cfg");
        qputenv("OMANEON_CONFIG_DIR", m_configDir.toUtf8());
        qunsetenv("OMANEON_EFFECT_PATH");
    }

    void cleanup()
    {
        const auto restore = [](const char *key, const QByteArray &val) {
            if (val.isNull()) {
                qunsetenv(key);
            } else {
                qputenv(key, val);
            }
        };
        restore("OMANEON_CONFIG_DIR", m_prevConfig);
        restore("OMANEON_EFFECT_PATH", m_prevEffects);
        restore("XDG_CONFIG_HOME", m_prevXdg);
    }

    void pathsAndUserDirectory()
    {
        EnvGuard env;
        env.unset("OMANEON_EFFECT_PATH");
        env.set("OMANEON_CONFIG_DIR", "/tmp/omaneon-custom-cfg");
        QCOMPARE(EffectRenderer::userEffectPath(), QString("/tmp/omaneon-custom-cfg/effects"));
        QCOMPARE(EffectRenderer::effectPaths(),
                 (QStringList{"/tmp/omaneon-custom-cfg/effects", "/usr/share/omaneon/effects"}));

        env.unset("OMANEON_CONFIG_DIR");
        env.set("XDG_CONFIG_HOME", "/tmp/omaneon-xdg-cfg");
        QCOMPARE(EffectRenderer::userEffectPath(), QString("/tmp/omaneon-xdg-cfg/omaneon/effects"));
        QCOMPARE(EffectRenderer::effectPaths(),
                 (QStringList{"/tmp/omaneon-xdg-cfg/omaneon/effects", "/usr/share/omaneon/effects"}));

        // End-to-end check: Daemon writes into XDG_CONFIG_HOME/omaneon/effects when OMANEON_EFFECT_PATH is unset.
        {
            const QString xdgRoot = freshSubdir("xdg-root");
            env.unset("OMANEON_EFFECT_PATH");
            env.unset("OMANEON_CONFIG_DIR");
            env.set("XDG_CONFIG_HOME", xdgRoot.toUtf8());
            VirtualEnumerator enumerator;
            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            const QByteArray src = simpleEffect("Xdg Effect", "#228844");
            const auto reply = rpc(socket, "effects.import", {
                {"id", "xdg_effect"},
                {"data", QString::fromLatin1(src.toBase64())},
                {"trust", true}
            });
            QVERIFY2(!reply.contains("error"), qPrintable(QJsonDocument(reply).toJson()));
            QCOMPARE(readBytes(xdgRoot + "/omaneon/effects/xdg_effect.qml"), src);
            QVERIFY(!rpc(socket, "effects.delete", {{"id", "xdg_effect"}}).contains("error"));
            QVERIFY(!QFileInfo::exists(xdgRoot + "/omaneon/effects/xdg_effect.qml"));
        }

        env.set("OMANEON_EFFECT_PATH", "/tmp/first:/tmp/second");
        QCOMPARE(EffectRenderer::userEffectPath(), QString("/tmp/first"));
        QCOMPARE(EffectRenderer::effectPaths(), (QStringList{"/tmp/first", "/tmp/second"}));

        env.set("OMANEON_EFFECT_PATH", "");
        QVERIFY(EffectRenderer::userEffectPath().isEmpty());
        QVERIFY(EffectRenderer::effectPaths().isEmpty());

        // With empty OMANEON_EFFECT_PATH, daemon refuses import and delete clearly.
        VirtualEnumerator enumerator;
        QTemporaryDir runtime("/tmp/omf.XXXXXX");
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        const auto importReply = rpc(socket, "effects.import", {
            {"id", "custom"},
            {"data", QString::fromLatin1(simpleEffect("Custom").toBase64())},
            {"trust", true}
        });
        QCOMPARE(importReply["error"].toObject()["code"].toString(), QString("effect_io_error"));
        QVERIFY(importReply["error"].toObject()["message"].toString().contains("user effects directory"));

        const auto deleteReply = rpc(socket, "effects.delete", {{"id", "custom"}});
        QCOMPARE(deleteReply["error"].toObject()["code"].toString(), QString("effect_io_error"));
        QVERIFY(deleteReply["error"].toObject()["message"].toString().contains("user effects directory"));
    }

    void cliParsing()
    {
        using C = Cli::Command;
        using A = Cli::EffectsAction;

        const auto list = Cli::parse({"effects"});
        QCOMPARE(list.command, C::Effects);
        QCOMPARE(list.effectsAction, A::List);
        QVERIFY(!list.json);

        const auto imp = Cli::parse({"effects", "import", "cool.qml", "--as", "my_cool-1",
                                     "--replace", "--trust", "--json"});
        QCOMPARE(imp.command, C::Effects);
        QCOMPARE(imp.effectsAction, A::Import);
        QCOMPARE(imp.effectFile, QString("cool.qml"));
        QCOMPARE(imp.effectAs, QString("my_cool-1"));
        QVERIFY(imp.replace);
        QVERIFY(imp.trust);
        QVERIFY(imp.json);

        const auto impDash = Cli::parse({"effects", "import", "--trust", "--", "-weird.qml"});
        QCOMPARE(impDash.command, C::Effects);
        QCOMPARE(impDash.effectsAction, A::Import);
        QCOMPARE(impDash.effectFile, QString("-weird.qml"));
        QVERIFY(impDash.trust);

        const auto exp = Cli::parse({"effects", "export", "solid", "/tmp/out.qml", "--replace", "--json"});
        QCOMPARE(exp.command, C::Effects);
        QCOMPARE(exp.effectsAction, A::Export);
        QCOMPARE(exp.effect, QString("solid"));
        QCOMPARE(exp.effectFile, QString("/tmp/out.qml"));
        QVERIFY(exp.replace);
        QVERIFY(exp.json);

        const auto del = Cli::parse({"effects", "delete", "--json", "--", "-broken"});
        QCOMPARE(del.command, C::Effects);
        QCOMPARE(del.effectsAction, A::Delete);
        QCOMPARE(del.effect, QString("-broken"));
        QVERIFY(del.json);

        for (const auto &bad : QList<QStringList>{
                 {"effects", "extra"},
                 {"effects", "--replace"},
                 {"effects", "--trust"},
                 {"effects", "--as", "x"},
                 {"effects", "import"},
                 {"effects", "import", "a.qml", "b.qml"},
                 {"effects", "import", "a.qml", "--as"},
                 {"effects", "import", "a.qml", "--as", ""},
                 {"effects", "import", "a.qml", "--as", "a", "--as", "b"},
                 {"effects", "import", "a.qml", "--trust", "--trust"},
                 {"effects", "export"},
                 {"effects", "export", "solid"},
                 {"effects", "export", "solid", "a.qml", "b.qml"},
                 {"effects", "export", "solid", "a.qml", "--trust"},
                 {"effects", "export", "solid", "a.qml", "--as", "x"},
                 {"effects", "delete"},
                 {"effects", "delete", "a", "b"},
                 {"effects", "delete", "a", "--replace"},
                 {"effects", "delete", "a", "--trust"},
                 {"effects", "delete", "a", "--as", "x"}}) {
            const auto parsed = Cli::parse(bad);
            QCOMPARE(parsed.command, C::Error);
            QVERIFY(!parsed.error.isEmpty());
        }
    }

    void importImmediatePersistentAndNonDisruptive()
    {
        EnvGuard env;
        const QString userDir = freshSubdir("user-effects");
        env.set("OMANEON_EFFECT_PATH", userDir.toUtf8());
        // Place an active audio+screen+time user effect that counts its own creation.
        writeBytes(userDir + "/running.qml",
                   "import QtQuick\n"
                   "import Omaneon.TestProbe 1.0\n"
                   "Item {\n"
                   "    readonly property string name: \"Running active\"\n"
                   "    property real time: 0\n"
                   "    property real audioLevel: 0\n"
                   "    property var screen: null\n"
                   "    Component.onCompleted: Probe.record()\n"
                   "    Rectangle { anchors.fill: parent; color: \"#223344\" }\n"
                   "}\n");

        QTemporaryDir runtime("/tmp/omf.XXXXXX");
        VirtualEnumerator enumerator;
        auto audioCounters = std::make_shared<CountingAudioSource::Counters>();
        auto screenCounters = std::make_shared<CountingScreenSource::Counters>();
        {
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            daemon.setAudioSource(std::make_unique<CountingAudioSource>(audioCounters));
            daemon.setScreenSource(std::make_unique<CountingScreenSource>(screenCounters));
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());

            QVERIFY(!rpc(socket, "effect.set", {{"id", "running"}}).contains("error"));
            const int probeAfterSelect = m_probeCalls;
            QVERIFY(probeAfterSelect > 0);
            QCOMPARE(audioCounters->starts, 1);
            QCOMPARE(audioCounters->stops, 0);
            QCOMPARE(screenCounters->starts, 1);
            QCOMPARE(screenCounters->stops, 0);
            const qint64 uptimeBefore = rpc(socket, "status")["result"].toObject()["uptimeSeconds"].toInteger();

            // Import a different effect: must appear immediately, not restart active effect, clock, audio or screen.
            const QByteArray imported = simpleEffect("Sparkle", "#44aa88");
            const auto reply = rpc(socket, "effects.import", {
                {"id", "sparkle"},
                {"data", QString::fromLatin1(imported.toBase64())},
                {"trust", true}
            });
            QVERIFY2(!reply.contains("error"), qPrintable(QJsonDocument(reply).toJson()));
            QCOMPARE(reply["result"].toObject()["id"].toString(), QString("sparkle"));
            QCOMPARE(reply["result"].toObject()["user"].toBool(), true);

            // Active effect, creation count, clock, audio and screen are untouched.
            QCOMPARE(rpc(socket, "effect.get")["result"].toObject()["id"].toString(), QString("running"));
            QCOMPARE(m_probeCalls, probeAfterSelect);
            QCOMPARE(audioCounters->starts, 1);
            QCOMPARE(audioCounters->stops, 0);
            QCOMPARE(screenCounters->starts, 1);
            QCOMPARE(screenCounters->stops, 0);
            QVERIFY(rpc(socket, "status")["result"].toObject()["uptimeSeconds"].toInteger() >= uptimeBefore);

            // Listed in effects.list with user=true (and bundled entries have user=false).
            const auto catalog = rpc(socket, "effects.list")["result"].toArray();
            bool sawSparkle = false;
            bool sawSolidBundled = false;
            for (const auto &v : catalog) {
                const auto obj = v.toObject();
                if (obj["id"] == "sparkle") {
                    sawSparkle = obj["user"].toBool() && obj["error"].toString().isEmpty();
                }
                if (obj["id"] == "solid") {
                    sawSolidBundled = !obj["user"].toBool() && obj["error"].toString().isEmpty();
                }
            }
            QVERIFY(sawSparkle);
            QVERIFY(sawSolidBundled);

            // Selectable immediately without daemon restart.
            QVERIFY(!rpc(socket, "effect.set", {{"id", "sparkle"}}).contains("error"));
            QTRY_VERIFY(([&] {
                const auto canvas = rpc(socket, "canvas.get")["result"].toObject();
                const auto img = QImage::fromData(QByteArray::fromBase64(canvas["data"].toString().toLatin1()));
                return img.pixelColor(50, 50) == QColor("#44aa88");
            })());
        }

        // Restart daemon: imported effect is still there and still active.
        Daemon restarted(runtime.filePath("daemon.sock"), &enumerator, {});
        QString error;
        QVERIFY2(restarted.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QCOMPARE(rpc(socket, "effect.get")["result"].toObject()["id"].toString(), QString("sparkle"));
        bool foundAfterRestart = false;
        for (const auto &v : rpc(socket, "effects.list")["result"].toArray()) {
            const auto obj = v.toObject();
            if (obj["id"] == "sparkle" && obj["user"].toBool() && obj["error"].toString().isEmpty()) {
                foundAfterRestart = true;
            }
        }
        QVERIFY(foundAfterRestart);
    }

    void trustGateExecutesNothingBeforeAcceptance()
    {
        EnvGuard env;
        const QString userDir = freshSubdir("user-effects");
        env.set("OMANEON_EFFECT_PATH", userDir.toUtf8());
        QTemporaryDir runtime(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/omf.XXXXXX");
        QVERIFY(runtime.isValid());
        VirtualEnumerator enumerator;
        auto daemon = std::make_unique<Daemon>(runtime.filePath("omaneon/daemon.sock"), &enumerator, QStringList{});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());

        const QByteArray probeBytes = probeEffect("Untrusted Probe");
        const QString probeFile = freshSubdir("src") + "/probe.qml";
        writeBytes(probeFile, probeBytes);

        // 1. Socket: missing trust, trust=false, trust="yes" -> never executes QML or writes file.
        for (const auto &params : QList<QJsonObject>{
                 {{"id", "probe"}, {"data", QString::fromLatin1(probeBytes.toBase64())}},
                 {{"id", "probe"}, {"data", QString::fromLatin1(probeBytes.toBase64())}, {"trust", false}},
                 {{"id", "probe"}, {"data", QString::fromLatin1(probeBytes.toBase64())}, {"trust", "yes"}}}) {
            const auto reply = rpc(socket, "effects.import", params);
            QVERIFY(reply.contains("error"));
            QCOMPARE(m_probeCalls, 0);
            QVERIFY(!QFileInfo::exists(userDir + "/probe.qml"));
        }

        // 2. Socket with trust=true but bad ID / bundled ID -> still rejected before execution.
        QCOMPARE(rpc(socket, "effects.import", {
                     {"id", "../escape"},
                     {"data", QString::fromLatin1(probeBytes.toBase64())},
                     {"trust", true}
                 })["error"].toObject()["code"].toString(), QString("invalid_params"));
        QCOMPARE(m_probeCalls, 0);
        QCOMPARE(rpc(socket, "effects.import", {
                     {"id", "solid"},
                     {"data", QString::fromLatin1(probeBytes.toBase64())},
                     {"trust", true}
                 })["error"].toObject()["code"].toString(), QString("effect_bundled"));
        QCOMPARE(m_probeCalls, 0);

        // 3. Unit tests of EffectFiles::confirmImport.
        {
            QString outText;
            QString inText("y\n");
            QTextStream in(&inText, QIODevice::ReadOnly);
            QTextStream err(&outText, QIODevice::WriteOnly);
            QVERIFY(!EffectFiles::confirmImport("probe", probeFile, false, true, true, in, err));
            QVERIFY(outText.contains("permissions"));
            QVERIFY(outText.contains("--trust"));
        }
        {
            QString outText;
            QString inText("n\n");
            QTextStream in(&inText, QIODevice::ReadOnly);
            QTextStream err(&outText, QIODevice::WriteOnly);
            QVERIFY(!EffectFiles::confirmImport("probe", probeFile, false, false, true, in, err));
            QVERIFY(outText.contains("permissions"));
        }
        {
            QString outText;
            QString inText("YES\n");
            QTextStream in(&inText, QIODevice::ReadOnly);
            QTextStream err(&outText, QIODevice::WriteOnly);
            QVERIFY(EffectFiles::confirmImport("probe", probeFile, false, false, true, in, err));
        }

        // 4. CLI subprocess without terminal (pipe) and without --trust -> refused, 0 executions.
        const auto runCli = [&](const QStringList &args) {
            return runCliBinary(binaryPath(), runtime.path(), args);
        };
        {
            const auto res = runCli({"effects", "import", probeFile});
            QCOMPARE(res.exitCode, 1);
            QVERIFY(res.out.isEmpty());
            QVERIFY(res.err.contains("user permissions"));
            QVERIFY(res.err.contains("--trust"));
            QCOMPARE(m_probeCalls, 0);
            QVERIFY(!QFileInfo::exists(userDir + "/probe.qml"));
        }
        // 5. CLI subprocess with --json and without --trust -> refused, stdout empty, 0 executions.
        {
            const auto res = runCli({"effects", "import", probeFile, "--json"});
            QCOMPARE(res.exitCode, 1);
            QVERIFY(res.out.isEmpty());
            QVERIFY(res.err.contains("user permissions"));
            QVERIFY(res.err.contains("--trust"));
            QCOMPARE(m_probeCalls, 0);
            QVERIFY(!QFileInfo::exists(userDir + "/probe.qml"));
        }

        // 6. Real PTY interactive CLI: decline ('n' and empty Enter) -> 0 executions, no file.
        const QMap<QString, QString> ptyEnv{{"XDG_RUNTIME_DIR", runtime.path()}};
        {
            const auto decline = runInPty(binaryPath(), {"effects", "import", probeFile}, ptyEnv, "n\n");
            QCOMPARE(decline.exitCode, 1);
            QVERIFY(decline.output.contains("user permissions"));
            QCOMPARE(m_probeCalls, 0);
            QVERIFY(!QFileInfo::exists(userDir + "/probe.qml"));
        }
        {
            const auto defaultNo = runInPty(binaryPath(), {"effects", "import", probeFile}, ptyEnv, "\n");
            QCOMPARE(defaultNo.exitCode, 1);
            QCOMPARE(m_probeCalls, 0);
            QVERIFY(!QFileInfo::exists(userDir + "/probe.qml"));
        }

        // 7. Real PTY interactive CLI: accept ('y') -> executes probe and imports!
        {
            const auto accept = runInPty(binaryPath(), {"effects", "import", probeFile}, ptyEnv, "y\n");
            QVERIFY2(accept.exitCode == 0, qPrintable(QString::fromUtf8(accept.output)));
            QVERIFY(accept.output.contains("user permissions"));
            QVERIFY(m_probeCalls > 0);
            QCOMPARE(readBytes(userDir + "/probe.qml"), probeBytes);
        }

        // 8. CLI with --trust --json: stdout holds ONLY valid JSON, no warning/prompt pollution.
        {
            const int before = m_probeCalls;
            const auto res = runCli(
                {"effects", "import", probeFile, "--as", "probe_json", "--trust", "--json"});
            QCOMPARE(res.exitCode, 0);
            QVERIFY(res.err.isEmpty());
            QJsonParseError parseError;
            const auto doc = QJsonDocument::fromJson(res.out, &parseError);
            QCOMPARE(parseError.error, QJsonParseError::NoError);
            QVERIFY(doc.isObject());
            QCOMPARE(doc.object()["id"].toString(), QString("probe_json"));
            QCOMPARE(doc.object()["user"].toBool(), true);
            QVERIFY(m_probeCalls > before);

            // Also verify `omaneon effects` lists the newly imported effect immediately.
            const auto listed = runCli({"effects"});
            QCOMPARE(listed.exitCode, 0);
            QVERIFY(listed.out.contains("probe_json\tUntrusted Probe\t0\t"));
        }
    }

    void exportRoundTripBytesAndAtomicOverwrite()
    {
        EnvGuard env;
        const QString userDir = freshSubdir("user-effects");
        env.set("OMANEON_EFFECT_PATH", userDir.toUtf8());
        QTemporaryDir runtime(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/omf.XXXXXX");
        QVERIFY(runtime.isValid());
        VirtualEnumerator enumerator;
        auto daemon = std::make_unique<Daemon>(runtime.filePath("omaneon/daemon.sock"), &enumerator, QStringList{});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());

        // Change solid's color parameter to prove parameter values are NOT included in export.
        QVERIFY(!rpc(socket, "color.set", {{"color", "#abcdef"}}).contains("error"));

        const auto runCli = [&](const QStringList &args) {
            return runCliBinary(binaryPath(), runtime.path(), args);
        };

        const QString outDir = freshSubdir("exports");
        const QString exportedSolid = outDir + "/solid-copy.qml";

        // 1. Export bundled solid and re-import under another ID -> byte-for-byte identical.
        {
            const auto res = runCli({"effects", "export", "solid", exportedSolid, "--json"});
            QCOMPARE(res.exitCode, 0);
            QVERIFY(res.err.isEmpty());
            const auto json = QJsonDocument::fromJson(res.out).object();
            QCOMPARE(json["id"].toString(), QString("solid"));
            QCOMPARE(json["path"].toString(), QFileInfo(exportedSolid).absoluteFilePath());
        }
        const QByteArray originalSolid = readBytes(":/effects/solid.qml");
        QVERIFY(!originalSolid.isEmpty());
        QCOMPARE(readBytes(exportedSolid), originalSolid);
        QVERIFY(!readBytes(exportedSolid).contains("#abcdef"));

        {
            const auto res = runCli(
                {"effects", "import", exportedSolid, "--as", "my_solid", "--trust"});
            QCOMPARE(res.exitCode, 0);
            QVERIFY(res.err.isEmpty());
            QCOMPARE(readBytes(userDir + "/my_solid.qml"), originalSolid);
        }

        // 2. Export without --replace refuses to overwrite existing file; --replace succeeds.
        writeBytes(exportedSolid, "do not overwrite");
        {
            const auto res = runCli({"effects", "export", "solid", exportedSolid});
            QCOMPARE(res.exitCode, 1);
            QVERIFY(res.out.isEmpty());
            QVERIFY(res.err.contains("--replace"));
            QCOMPARE(readBytes(exportedSolid), QByteArray("do not overwrite"));
            QCOMPARE(QDir(outDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).size(), 1);
        }
        {
            const auto res = runCli({"effects", "export", "solid", exportedSolid, "--replace"});
            QCOMPARE(res.exitCode, 0);
            QVERIFY(res.err.isEmpty());
            QCOMPARE(readBytes(exportedSolid), originalSolid);
            QCOMPARE(QDir(outDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).size(), 1);
        }

        // 3. Close the TOCTOU race: destination appears right before atomic publish without --replace.
        {
            const QString raceDir = freshSubdir("race");
            const QString raceDest = raceDir + "/target.qml";
            QString writeError;
            const bool ok = EffectFiles::writeExportFile(
                raceDest, originalSolid, false, &writeError, [&] {
                    writeBytes(raceDest, "raced-file");
                });
            QVERIFY(!ok);
            QVERIFY(writeError.contains("--replace"));
            QCOMPARE(readBytes(raceDest), QByteArray("raced-file"));
            QCOMPARE(QDir(raceDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden),
                     QStringList{"target.qml"});
        }

        // 4. Failed export (missing effect / destination is a directory) leaves nothing behind.
        {
            const QString failDir = freshSubdir("export-fail");
            const auto res = runCli({"effects", "export", "nonexistent", failDir + "/x.qml"});
            QCOMPARE(res.exitCode, 1);
            QVERIFY(QDir(failDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty());
        }
        {
            const auto res = runCli({"effects", "export", "solid", outDir});
            QCOMPARE(res.exitCode, 1);
            QVERIFY(!res.err.isEmpty());
        }

        // 5. Exact byte round-trip: UTF-8 BOM + CRLF + non-ASCII comments + missing final newline.
        QByteArray tricky = QByteArray("\xEF\xBB\xBF", 3)
            + QByteArray("// Caf\xC3\xA9 \xE2\x80\x94 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xF0\x9F\x8C\x88\r\n"
                         "import QtQuick\r\n"
                         "Item {\r\n"
                         "    readonly property string name: \"Tricky bytes\"\r\n"
                         "    Rectangle { anchors.fill: parent; color: \"#224466\" }\r\n"
                         "}");
        const QString trickySrc = outDir + "/tricky.qml";
        const QString trickyOut = outDir + "/tricky-exported.qml";
        writeBytes(trickySrc, tricky);
        {
            const auto res = runCli({"effects", "import", trickySrc, "--trust"});
            QVERIFY2(res.exitCode == 0, qPrintable(QString::fromUtf8(res.err)));
            QCOMPARE(readBytes(userDir + "/tricky.qml"), tricky);
        }
        {
            const auto res = runCli({"effects", "export", "tricky", trickyOut});
            QVERIFY2(res.exitCode == 0, qPrintable(QString::fromUtf8(res.err)));
            QCOMPARE(readBytes(trickyOut), tricky);
        }
        {
            const auto res = runCli({"effects", "import", trickyOut, "--as", "tricky2", "--trust"});
            QVERIFY2(res.exitCode == 0, qPrintable(QString::fromUtf8(res.err)));
            QCOMPARE(readBytes(userDir + "/tricky2.qml"), tricky);
        }
        // Verify tricky2 still loads and runs after a full daemon restart.
        socket.disconnectFromServer();
        daemon.reset();
        daemon = std::make_unique<Daemon>(runtime.filePath("omaneon/daemon.sock"), &enumerator, QStringList{});
        QVERIFY2(daemon->start(&error), qPrintable(error));
        socket.connectToServer(runtime.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QVERIFY2(!rpc(socket, "effect.set", {{"id", "tricky2"}}).contains("error"),
                 "UTF-8 BOM + CRLF + missing final newline effect failed after restart");
    }

    void sizeUtf8AndEscapingLimits()
    {
        EnvGuard env;
        const QString userDir = freshSubdir("user-effects");
        env.set("OMANEON_EFFECT_PATH", userDir.toUtf8());
        QTemporaryDir runtime(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/omf.XXXXXX");
        QVERIFY(runtime.isValid());
        VirtualEnumerator enumerator;
        auto daemon = std::make_unique<Daemon>(runtime.filePath("omaneon/daemon.sock"), &enumerator, QStringList{});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());

        const auto runCli = [&](const QStringList &args) {
            return runCliBinary(binaryPath(), runtime.path(), args);
        };

        const auto makePadded = [](char fill, qsizetype totalSize) {
            const QByteArray head = "import QtQuick\nItem { readonly property string name: \"Padded\" }\n// ";
            const qsizetype pad = totalSize - head.size();
            return head + QByteArray(pad, fill);
        };

        // 1. Legal 256 KiB files full of quotes, newlines, and control characters work BOTH ways.
        const QString srcDir = freshSubdir("padded");
        struct Case { const char *id; char ch; };
        for (const auto &c : QList<Case>{{"quotes_256k", '"'}, {"newlines_256k", '\n'}, {"ctrl_256k", '\x01'}}) {
            const QByteArray content = makePadded(c.ch, EffectFiles::MaxBytes);
            QCOMPARE(content.size(), EffectFiles::MaxBytes);
            const QString inFile = srcDir + '/' + c.id + ".qml";
            const QString outFile = srcDir + '/' + c.id + "-out.qml";
            writeBytes(inFile, content);
            const auto imp = runCli({"effects", "import", inFile, "--trust"});
            QVERIFY2(imp.exitCode == 0, qPrintable(QString("id=%1 err=%2").arg(c.id, QString::fromUtf8(imp.err))));
            QCOMPARE(readBytes(userDir + '/' + c.id + ".qml"), content);
            const auto exp = runCli({"effects", "export", c.id, outFile});
            QVERIFY2(exp.exitCode == 0, qPrintable(QString("id=%1 err=%2").arg(c.id, QString::fromUtf8(exp.err))));
            QCOMPARE(readBytes(outFile), content);
        }

        // 2. Oversized (256 KiB + 1) rejected by BOTH daemon AND CLI (including >1 MiB file).
        const QByteArray overOne = makePadded('a', EffectFiles::MaxBytes + 1);
        const auto daemonOver = rpc(socket, "effects.import", {
            {"id", "too_big"},
            {"data", QString::fromLatin1(overOne.toBase64())},
            {"trust", true}
        });
        QCOMPARE(daemonOver["error"].toObject()["code"].toString(), QString("invalid_params"));
        QVERIFY(daemonOver["error"].toObject()["message"].toString().contains("256 KiB"));
        QVERIFY(!QFileInfo::exists(userDir + "/too_big.qml"));

        const QString bigFile = srcDir + "/huge.qml";
        writeBytes(bigFile, makePadded('"', 2 * 1024 * 1024));
        {
            const auto res = runCli({"effects", "import", bigFile, "--trust"});
            QCOMPARE(res.exitCode, 1);
            QVERIFY(res.err.contains("256 KiB"));
            QVERIFY(!QFileInfo::exists(userDir + "/huge.qml"));
        }

        // 3. Invalid UTF-8 rejected by BOTH daemon AND CLI.
        for (const QByteArray &badUtf8 : QList<QByteArray>{
                 QByteArray("import QtQuick\n// \xff\xfe\nItem { readonly property string name: \"x\" }\n"),
                 QByteArray("import QtQuick\n// \x80\nItem { readonly property string name: \"x\" }\n"),
                 QByteArray("import QtQuick\n// \xc0\xaf\nItem { readonly property string name: \"x\" }\n"),
                 QByteArray("import QtQuick\n// \xed\xa0\x80\nItem { readonly property string name: \"x\" }\n"),
                 QByteArray("import QtQuick\n// \xe2\x82")}) {
            const auto reply = rpc(socket, "effects.import", {
                {"id", "bad_utf8"},
                {"data", QString::fromLatin1(badUtf8.toBase64())},
                {"trust", true}
            });
            QCOMPARE(reply["error"].toObject()["code"].toString(), QString("invalid_params"));
            QVERIFY(reply["error"].toObject()["message"].toString().contains("UTF-8"));
        }
        const QString badUtf8File = srcDir + "/bad_utf8.qml";
        writeBytes(badUtf8File, QByteArray("\xff\xfe"));
        {
            const auto res = runCli({"effects", "import", badUtf8File, "--trust"});
            QCOMPARE(res.exitCode, 1);
            QVERIFY(res.err.contains("UTF-8"));
        }

        // 4. Invalid base64 rejected by daemon.
        QCOMPARE(rpc(socket, "effects.import", {
                     {"id", "bad_b64"},
                     {"data", "not!valid!base64"},
                     {"trust", true}
                 })["error"].toObject()["code"].toString(), QString("invalid_params"));
    }

    void validationBundledAndCollisionErrors()
    {
        EnvGuard env;
        const QString userDir = freshSubdir("user-effects");
        const QString bundledDir = freshSubdir("bundled-effects");
        // Put a BROKEN effect in the bundled directory to prove bundled refusal does not require health.
        writeBytes(bundledDir + "/broken_bundled.qml", "import QtQuick\nItem { broken syntax");
        env.set("OMANEON_EFFECT_PATH", (userDir + ":" + bundledDir).toUtf8());

        QTemporaryDir runtime("/tmp/omf.XXXXXX");
        VirtualEnumerator enumerator;
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());

        const auto catalogBefore = rpc(socket, "effects.list")["result"].toArray();
        const QByteArray valid = simpleEffect("Valid");

        // 1. Bad QML syntax, missing name, invalid parameter, infinite loop.
        for (const QByteArray &badQml : QList<QByteArray>{
                 "import QtQuick\nItem { broken syntax",
                 "import QtQuick\nItem { Rectangle { anchors.fill: parent } }",
                 "import QtQuick\nItem { readonly property string name: \"Bad\"\n"
                 "  readonly property var parameters: [{property: \"missing\", label: \"M\", type: \"number\", default: 1}] }",
                 "import QtQuick\nItem { readonly property string name: \"Loop\"\n"
                 "  Component.onCompleted: { while (true) {} } }"}) {
            const auto reply = rpc(socket, "effects.import", {
                {"id", "bad_effect"},
                {"data", QString::fromLatin1(badQml.toBase64())},
                {"trust", true}
            });
            QCOMPARE(reply["error"].toObject()["code"].toString(), QString("invalid_effect"));
            QVERIFY(QDir(userDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty());
        }
        QCOMPARE(rpc(socket, "effects.list")["result"].toArray(), catalogBefore);

        // 2. Bad IDs.
        for (const QString &badId : QStringList{
                 "", "-start", "_start", "a.b", "../evil", "a/b", "has space",
                 QString::fromUtf8("caf\xC3\xA9"), QString(252, 'a')}) {
            const auto reply = rpc(socket, "effects.import", {
                {"id", badId},
                {"data", QString::fromLatin1(valid.toBase64())},
                {"trust", true}
            });
            QCOMPARE(reply["error"].toObject()["code"].toString(), QString("invalid_params"));
        }
        QVERIFY(QDir(userDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty());

        // 3. Bundled IDs (both embedded :/effects and broken bundled dir) refused even with replace=true.
        for (const QString &bundledId : QStringList{"solid", "rainbow", "broken_bundled"}) {
            const auto reply = rpc(socket, "effects.import", {
                {"id", bundledId},
                {"data", QString::fromLatin1(valid.toBase64())},
                {"trust", true},
                {"replace", true}
            });
            QCOMPARE(reply["error"].toObject()["code"].toString(), QString("effect_bundled"));
            QVERIFY(reply["error"].toObject()["message"].toString().contains("--as"));
        }
        QVERIFY(QDir(userDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty());

        // 4. Existing user effect without replace=true fails and leaves original untouched.
        const QByteArray first = simpleEffect("First", "#111111");
        const QByteArray second = simpleEffect("Second", "#222222");
        QVERIFY(!rpc(socket, "effects.import", {
                     {"id", "mine"},
                     {"data", QString::fromLatin1(first.toBase64())},
                     {"trust", true}
                 }).contains("error"));
        const auto existsReply = rpc(socket, "effects.import", {
            {"id", "mine"},
            {"data", QString::fromLatin1(second.toBase64())},
            {"trust", true}
        });
        QCOMPARE(existsReply["error"].toObject()["code"].toString(), QString("effect_exists"));
        QVERIFY(existsReply["error"].toObject()["message"].toString().contains("--replace"));
        QCOMPARE(readBytes(userDir + "/mine.qml"), first);

        // 5. Replacing a hand-placed broken user effect fails without --replace and heals with --replace.
        writeBytes(userDir + "/handbroken.qml", "import QtQuick\nItem { broken");
        QCOMPARE(rpc(socket, "effects.import", {
                     {"id", "handbroken"},
                     {"data", QString::fromLatin1(valid.toBase64())},
                     {"trust", true}
                 })["error"].toObject()["code"].toString(), QString("effect_exists"));
        QVERIFY(!rpc(socket, "effects.import", {
                     {"id", "handbroken"},
                     {"data", QString::fromLatin1(valid.toBase64())},
                     {"trust", true},
                     {"replace", true}
                 }).contains("error"));
        QVERIFY(!rpc(socket, "effect.set", {{"id", "handbroken"}}).contains("error"));
    }

    void atomicReplaceAndActiveReload()
    {
        EnvGuard env;
        const QString userDir = freshSubdir("user-effects");
        env.set("OMANEON_EFFECT_PATH", userDir.toUtf8());
        QTemporaryDir runtime("/tmp/omf.XXXXXX");
        VirtualEnumerator enumerator;

        const QByteArray v1 = R"QML(import QtQuick
Item {
    id: root
    readonly property string name: "Dynamic v1"
    property color accent: "#ffffff"
    property real speed: 1
    property color tint: accent
    property color accent2: "#ff0000"
    property string mode: "a"
    property bool removed: false
    readonly property var parameters: [
        {property: "speed", label: "Speed", type: "number", default: 1, min: 0, max: 10, step: 1},
        {property: "tint", label: "Tint", type: "color", default: "accent"},
        {property: "accent2", label: "Accent2", type: "color", default: "red"},
        {property: "mode", label: "Mode", type: "combobox", default: "a", values: ["a", "b"]},
        {property: "removed", label: "Removed", type: "boolean", default: false}
    ]
    Rectangle { anchors.fill: parent; color: "#aa0000" }
})QML";

        const QByteArray v2 = R"QML(import QtQuick
Item {
    id: root
    readonly property string name: "Dynamic v2"
    property real speed: 2
    property color tint: "#ffffff"
    property color accent2: "#00ff00"
    property string mode: "a"
    property real added: 4
    readonly property var parameters: [
        {property: "speed", label: "Speed", type: "number", default: 2, min: 0, max: 5, step: 1},
        {property: "tint", label: "Tint", type: "color", default: "#ffffff"},
        {property: "accent2", label: "Accent2", type: "color", default: "green"},
        {property: "mode", label: "Mode", type: "combobox", default: "a", values: ["a", "b", "c"]},
        {property: "added", label: "Added", type: "number", default: 4, min: 0, max: 10, step: 1}
    ]
    Rectangle { anchors.fill: parent; color: "#00aa00" }
})QML";

        const QByteArray badReloadWithRemembered = R"QML(import QtQuick
Item {
    id: root
    readonly property string name: "Bad on remembered"
    property string mode: "a"
    onModeChanged: { if (mode === "b") missingGlobal.explode(); }
    readonly property var parameters: [
        {property: "mode", label: "Mode", type: "combobox", default: "a", values: ["a", "b"]}
    ]
    Rectangle { anchors.fill: parent; color: "#0000aa" }
})QML";

        auto paramOf = [](const QJsonObject &state, const QString &key) {
            for (const auto &v : state["parameters"].toArray()) {
                if (v.toObject()["property"] == key) {
                    return v.toObject();
                }
            }
            return QJsonObject{};
        };

        {
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());

            QVERIFY(!rpc(socket, "effects.import", {
                         {"id", "dyn"},
                         {"data", QString::fromLatin1(v1.toBase64())},
                         {"trust", true}
                     }).contains("error"));
            QVERIFY(!rpc(socket, "effect.set", {
                         {"id", "dyn"},
                         {"parameters", QJsonObject{
                              {"speed", 8},
                              {"tint", "#123456"},
                              {"accent2", "blue"},
                              {"mode", "b"},
                              {"removed", true}
                          }}
                     }).contains("error"));
            QTRY_VERIFY(([&] {
                const auto canvas = rpc(socket, "canvas.get")["result"].toObject();
                const auto img = QImage::fromData(QByteArray::fromBase64(canvas["data"].toString().toLatin1()));
                return img.pixelColor(50, 50) == QColor("#aa0000");
            })());

            // Failed replacement (invalid QML) leaves v1 file, active effect and catalog intact.
            const auto beforeState = rpc(socket, "effect.get")["result"].toObject();
            QCOMPARE(rpc(socket, "effects.import", {
                         {"id", "dyn"},
                         {"data", QString::fromLatin1(QByteArray("import QtQuick\nItem { broken").toBase64())},
                         {"trust", true},
                         {"replace", true}
                     })["error"].toObject()["code"].toString(), QString("invalid_effect"));
            QCOMPARE(readBytes(userDir + "/dyn.qml"), v1);
            QCOMPARE(rpc(socket, "effect.get")["result"].toObject(), beforeState);

            // Failed active reload (valid with defaults, fails with remembered mode="b") leaves v1 intact.
            QCOMPARE(rpc(socket, "effects.import", {
                         {"id", "dyn"},
                         {"data", QString::fromLatin1(badReloadWithRemembered.toBase64())},
                         {"trust", true},
                         {"replace", true}
                     })["error"].toObject()["code"].toString(), QString("invalid_effect"));
            QCOMPARE(readBytes(userDir + "/dyn.qml"), v1);
            QCOMPARE(rpc(socket, "effect.get")["result"].toObject(), beforeState);

            // Failed write (read-only user directory) leaves v1 intact and no staging file.
            QCOMPARE(::chmod(QFile::encodeName(userDir).constData(), 0500), 0);
            const auto roReply = rpc(socket, "effects.import", {
                {"id", "dyn"},
                {"data", QString::fromLatin1(v2.toBase64())},
                {"trust", true},
                {"replace", true}
            });
            QCOMPARE(::chmod(QFile::encodeName(userDir).constData(), 0700), 0);
            QCOMPARE(roReply["error"].toObject()["code"].toString(), QString("effect_io_error"));
            QCOMPARE(readBytes(userDir + "/dyn.qml"), v1);
            QCOMPARE(rpc(socket, "effect.get")["result"].toObject(), beforeState);
            QCOMPARE(QDir(userDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden),
                     QStringList{"dyn.qml"});

            // Successful replacement reloads active effect, keeping valid values and defaulting the rest.
            const auto okReply = rpc(socket, "effects.import", {
                {"id", "dyn"},
                {"data", QString::fromLatin1(v2.toBase64())},
                {"trust", true},
                {"replace", true}
            });
            QVERIFY2(!okReply.contains("error"), qPrintable(QJsonDocument(okReply).toJson()));
            QCOMPARE(readBytes(userDir + "/dyn.qml"), v2);
            QCOMPARE(QDir(userDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden),
                     QStringList{"dyn.qml"});

            const auto afterState = rpc(socket, "effect.get")["result"].toObject();
            QCOMPARE(afterState["id"].toString(), QString("dyn"));
            QCOMPARE(paramOf(afterState, "speed")["value"].toDouble(), 2.0);
            QCOMPARE(paramOf(afterState, "tint")["value"].toString(), QString("#123456"));
            QVERIFY(!paramOf(afterState, "tint").contains("linked"));
            QCOMPARE(paramOf(afterState, "accent2")["linked"].toString(), QString("blue"));
            QCOMPARE(paramOf(afterState, "mode")["value"].toString(), QString("b"));
            QCOMPARE(paramOf(afterState, "added")["value"].toDouble(), 4.0);
            QVERIFY(paramOf(afterState, "removed").isEmpty());

            QTRY_VERIFY(([&] {
                const auto canvas = rpc(socket, "canvas.get")["result"].toObject();
                const auto img = QImage::fromData(QByteArray::fromBase64(canvas["data"].toString().toLatin1()));
                return img.pixelColor(50, 50) == QColor("#00aa00");
            })());
        }

        // Restart preserves the reloaded state cleanly.
        Daemon restarted(runtime.filePath("daemon.sock"), &enumerator, {});
        QString error;
        QVERIFY2(restarted.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        const auto restored = rpc(socket, "effect.get")["result"].toObject();
        QCOMPARE(restored["id"].toString(), QString("dyn"));
        QCOMPARE(paramOf(restored, "speed")["value"].toDouble(), 2.0);
        QCOMPARE(paramOf(restored, "tint")["value"].toString(), QString("#123456"));
        QCOMPARE(paramOf(restored, "accent2")["linked"].toString(), QString("blue"));
        QCOMPARE(paramOf(restored, "mode")["value"].toString(), QString("b"));
        QCOMPARE(paramOf(restored, "added")["value"].toDouble(), 4.0);

        // Replacing an INACTIVE effect with remembered values that became invalid still allows selecting it.
        QVERIFY(!rpc(socket, "effect.set", {{"id", "solid"}}).contains("error"));
        const QByteArray v3 = R"QML(import QtQuick
Item {
    id: root
    readonly property string name: "Dynamic v3"
    property real added: 1
    readonly property var parameters: [
        {property: "added", label: "Added", type: "number", default: 1, min: 0, max: 2, step: 1}
    ]
    Rectangle { anchors.fill: parent; color: "#0000cc" }
})QML";
        QVERIFY(!rpc(socket, "effects.import", {
                     {"id", "dyn"},
                     {"data", QString::fromLatin1(v3.toBase64())},
                     {"trust", true},
                     {"replace", true}
                 }).contains("error"));
        QCOMPARE(rpc(socket, "effect.get")["result"].toObject()["id"].toString(), QString("solid"));
        const auto selectedV3 = rpc(socket, "effect.set", {{"id", "dyn"}});
        QVERIFY2(!selectedV3.contains("error"), qPrintable(QJsonDocument(selectedV3).toJson()));
        QCOMPARE(paramOf(selectedV3["result"].toObject(), "added")["value"].toDouble(), 1.0);
    }

    void deleteRulesShadowsProfilesAndSymlinks()
    {
        EnvGuard env;
        const QString userDir = freshSubdir("user-effects");
        const QString outsideDir = freshSubdir("outside");
        // Hand-place: a broken effect with legal ID, broken effects with non-import IDs,
        // a hand-placed shadow of bundled 'solid', and a symlink pointing outside.
        writeBytes(userDir + "/broken.qml", "import QtQuick\nItem { broken");
        writeBytes(userDir + "/my weird effect.qml", "import QtQuick\nItem { broken");
        writeBytes(userDir + "/-dash-start.qml", "import QtQuick\nItem { broken");
        writeBytes(userDir + "/solid.qml", simpleEffect("Shadow Solid", "#770077"));
        writeBytes(outsideDir + "/secret.qml", simpleEffect("Outside Secret", "#888888"));
        QVERIFY(QFile::link(outsideDir + "/secret.qml", userDir + "/linked.qml"));
        writeBytes(outsideDir + "/escape.qml", "keep me");

        env.set("OMANEON_EFFECT_PATH", userDir.toUtf8());
        QTemporaryDir runtime(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/omf.XXXXXX");
        QVERIFY(runtime.isValid());
        VirtualEnumerator enumerator;
        auto daemon = std::make_unique<Daemon>(runtime.filePath("omaneon/daemon.sock"), &enumerator, QStringList{});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());

        // 1. Hand-placed shadow 'solid' is active -> delete refused as active.
        QCOMPARE(rpc(socket, "effect.get")["result"].toObject()["id"].toString(), QString("solid"));
        const auto activeShadowDel = rpc(socket, "effects.delete", {{"id", "solid"}});
        QCOMPARE(activeShadowDel["error"].toObject()["code"].toString(), QString("effect_active"));
        QVERIFY(activeShadowDel["error"].toObject()["message"].toString().contains("select another"));

        // Switch away to rainbow; now deleting 'solid' removes user shadow and reveals bundled solid!
        QVERIFY(!rpc(socket, "effect.set", {{"id", "rainbow"}}).contains("error"));
        QVERIFY(!rpc(socket, "effects.delete", {{"id", "solid"}}).contains("error"));
        QVERIFY(!QFileInfo::exists(userDir + "/solid.qml"));
        bool revealedBundledSolid = false;
        for (const auto &v : rpc(socket, "effects.list")["result"].toArray()) {
            const auto obj = v.toObject();
            if (obj["id"] == "solid") {
                QVERIFY(!obj["user"].toBool());
                QVERIFY(obj["error"].toString().isEmpty());
                revealedBundledSolid = true;
            }
        }
        QVERIFY(revealedBundledSolid);
        QVERIFY(!rpc(socket, "effect.set", {{"id", "solid"}}).contains("error"));

        // 2. Deleting bundled effect (rainbow or revealed solid) is refused.
        QCOMPARE(rpc(socket, "effects.delete", {{"id", "rainbow"}})["error"].toObject()["code"].toString(),
                 QString("effect_bundled"));
        QCOMPARE(rpc(socket, "effects.delete", {{"id", "solid"}})["error"].toObject()["code"].toString(),
                 QString("effect_bundled"));

        // 3. Broken user effects (including illegal import IDs) can be deleted.
        for (const QString &id : QStringList{"broken", "my weird effect"}) {
            QVERIFY(!rpc(socket, "effects.delete", {{"id", id}}).contains("error"));
            QVERIFY(!QFileInfo::exists(userDir + '/' + id + ".qml"));
        }
        // Delete '-dash-start' via CLI with '--'.
        {
            const auto res = runCliBinary(binaryPath(), runtime.path(),
                                          {"effects", "delete", "--json", "--", "-dash-start"});
            QCOMPARE(res.exitCode, 0);
            QCOMPARE(QJsonDocument::fromJson(res.out).object()["id"].toString(),
                     QString("-dash-start"));
            QVERIFY(!QFileInfo::exists(userDir + "/-dash-start.qml"));
        }

        // 4. Path traversal attempts are refused and outside files stay untouched.
        for (const QString &traversal : QStringList{"../outside/escape", "sub/file", "..", ".hidden"}) {
            QCOMPARE(rpc(socket, "effects.delete", {{"id", traversal}})["error"].toObject()["code"].toString(),
                     QString("invalid_params"));
        }
        QCOMPARE(readBytes(outsideDir + "/escape.qml"), QByteArray("keep me"));

        // 5. Symlink entry inside userDir: never written or deleted through.
        QCOMPARE(rpc(socket, "effects.import", {
                     {"id", "linked"},
                     {"data", QString::fromLatin1(simpleEffect("Overwrite").toBase64())},
                     {"trust", true},
                     {"replace", true}
                 })["error"].toObject()["code"].toString(), QString("effect_io_error"));
        QCOMPARE(readBytes(outsideDir + "/secret.qml"), simpleEffect("Outside Secret", "#888888"));

        QCOMPARE(rpc(socket, "effects.delete", {{"id", "linked"}})["error"].toObject()["code"].toString(),
                 QString("effect_io_error"));
        QVERIFY(QFileInfo(userDir + "/linked.qml").isSymLink());
        QCOMPARE(readBytes(outsideDir + "/secret.qml"), simpleEffect("Outside Secret", "#888888"));

        // 6. Active user effect cannot be deleted; after switching away it can; profile gets invalid_profile.
        QVERIFY(!rpc(socket, "effects.import", {
                     {"id", "custom_prof"},
                     {"data", QString::fromLatin1(simpleEffect("Custom Prof", "#336699").toBase64())},
                     {"trust", true}
                 }).contains("error"));
        QVERIFY(!rpc(socket, "effect.set", {{"id", "custom_prof"}}).contains("error"));
        QVERIFY(!rpc(socket, "profile.save", {{"name", "UsesCustom"}}).contains("error"));

        QCOMPARE(rpc(socket, "effects.delete", {{"id", "custom_prof"}})["error"].toObject()["code"].toString(),
                 QString("effect_active"));
        QVERIFY(!rpc(socket, "effect.set", {{"id", "solid"}}).contains("error"));
        QVERIFY(!rpc(socket, "effects.delete", {{"id", "custom_prof"}}).contains("error"));
        QVERIFY(!QFileInfo::exists(userDir + "/custom_prof.qml"));

        const auto applyReply = rpc(socket, "profile.apply", {{"name", "UsesCustom"}});
        QCOMPARE(applyReply["error"].toObject()["code"].toString(), QString("invalid_profile"));

        // 7. A hand-placed broken shadow of bundled 'solid' can be deleted while bundled 'solid' is active.
        socket.disconnectFromServer();
        daemon.reset();
        writeBytes(userDir + "/solid.qml", "import QtQuick\nItem { broken");
        daemon = std::make_unique<Daemon>(runtime.filePath("omaneon/daemon.sock"), &enumerator, QStringList{});
        QVERIFY2(daemon->start(&error), qPrintable(error));
        socket.connectToServer(runtime.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QCOMPARE(rpc(socket, "effect.get")["result"].toObject()["id"].toString(), QString("solid"));
        QVERIFY(!rpc(socket, "effects.delete", {{"id", "solid"}}).contains("error"));
        QVERIFY(!QFileInfo::exists(userDir + "/solid.qml"));
        int solidEntries = 0;
        for (const auto &v : rpc(socket, "effects.list")["result"].toArray()) {
            const auto obj = v.toObject();
            if (obj["id"] == "solid") {
                QVERIFY(!obj["user"].toBool());
                QVERIFY(obj["error"].toString().isEmpty());
                ++solidEntries;
            }
        }
        QCOMPARE(solidEntries, 1);
    }

    void symlinkedUserDirectoryRefused()
    {
        EnvGuard env;
        const QString realDir = freshSubdir("outside-dir");
        writeBytes(realDir + "/victim.qml", simpleEffect("Victim"));
        const QString linkParent = freshSubdir("link-parent");
        const QString linkDir = linkParent + "/effects";
        QVERIFY(QFile::link(realDir, linkDir));

        env.set("OMANEON_EFFECT_PATH", linkDir.toUtf8());
        QTemporaryDir runtime("/tmp/omf.XXXXXX");
        VirtualEnumerator enumerator;
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());

        QCOMPARE(rpc(socket, "effects.import", {
                     {"id", "injected"},
                     {"data", QString::fromLatin1(simpleEffect("Injected").toBase64())},
                     {"trust", true}
                 })["error"].toObject()["code"].toString(), QString("effect_io_error"));
        QVERIFY(!QFileInfo::exists(realDir + "/injected.qml"));

        QCOMPARE(rpc(socket, "effects.delete", {{"id", "victim"}})["error"].toObject()["code"].toString(),
                 QString("effect_io_error"));
        QVERIFY(QFileInfo::exists(realDir + "/victim.qml"));
    }

    void writeUserEffectAtomicRaces()
    {
        const QByteArray fresh = simpleEffect("Fresh", "#123456");
        const QByteArray raced = simpleEffect("Raced", "#654321");
        const QByteArray outsideSecret = simpleEffect("Outside Secret", "#abcdef");

        // 1. Race without replace: file created before publish must NOT be overwritten,
        //    and the staging file must never be discoverable as an effect or left behind.
        {
            const QString dir = freshSubdir("user-race-file");
            bool hookRan = false;
            QString code;
            QString error;
            const bool ok = EffectFiles::writeUserEffect(
                dir, "raced", fresh, false, &code, &error, [&] {
                    hookRan = true;
                    const auto entries = QDir(dir).entryList(
                        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
                    QCOMPARE(entries.size(), 1);
                    QVERIFY(!entries.first().endsWith(".qml"));
                    EffectRenderer probe;
                    QString probeErr;
                    QVERIFY2(probe.initialize(&probeErr), qPrintable(probeErr));
                    QVERIFY(probe.discover({dir}, dir).isEmpty());
                    writeBytes(dir + "/raced.qml", raced);
                });
            QVERIFY(hookRan);
            QVERIFY(!ok);
            QCOMPARE(code, QString("effect_exists"));
            QVERIFY(error.contains("--replace"));
            QCOMPARE(readBytes(dir + "/raced.qml"), raced);
            QCOMPARE(QDir(dir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden),
                     QStringList{"raced.qml"});
        }

        // 2. Race without replace: symlink placed before publish must NOT be followed or overwritten.
        {
            const QString dir = freshSubdir("user-race-symlink-noreplace");
            const QString outsideDir = freshSubdir("outside-noreplace");
            const QString outsideFile = outsideDir + "/secret.qml";
            writeBytes(outsideFile, outsideSecret);
            QString code;
            QString error;
            const bool ok = EffectFiles::writeUserEffect(
                dir, "sym", fresh, false, &code, &error, [&] {
                    QVERIFY(QFile::link(outsideFile, dir + "/sym.qml"));
                });
            QVERIFY(!ok);
            QCOMPARE(code, QString("effect_io_error"));
            QVERIFY(QFileInfo(dir + "/sym.qml").isSymLink());
            QCOMPARE(readBytes(outsideFile), outsideSecret);
            QCOMPARE(QDir(dir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden),
                     QStringList{"sym.qml"});
        }

        // 3. Race with replace: symlink swapped in before publish must NOT be followed.
        {
            const QString dir = freshSubdir("user-race-symlink-replace");
            const QString outsideDir = freshSubdir("outside-replace");
            const QString outsideFile = outsideDir + "/secret.qml";
            writeBytes(outsideFile, outsideSecret);
            writeBytes(dir + "/sym.qml", raced);
            QString code;
            QString error;
            const bool ok = EffectFiles::writeUserEffect(
                dir, "sym", fresh, true, &code, &error, [&] {
                    QVERIFY(QFile::remove(dir + "/sym.qml"));
                    QVERIFY(QFile::link(outsideFile, dir + "/sym.qml"));
                });
            QVERIFY2(ok, qPrintable(error));
            QCOMPARE(readBytes(outsideFile), outsideSecret);
            QVERIFY(!QFileInfo(dir + "/sym.qml").isSymLink());
            QCOMPARE(readBytes(dir + "/sym.qml"), fresh);
            QCOMPARE(QDir(dir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden),
                     QStringList{"sym.qml"});
        }

        // 4. Directory swapped to a symlink before publish: pinned dirfd still writes to the original directory.
        {
            const QString parent = freshSubdir("dir-swap-parent");
            const QString originalDir = parent + "/effects";
            const QString movedDir = parent + "/effects-moved";
            const QString outsideDir = freshSubdir("dir-swap-outside");
            QVERIFY(QDir().mkpath(originalDir));
            QString code;
            QString error;
            const bool ok = EffectFiles::writeUserEffect(
                originalDir, "pinned", fresh, false, &code, &error, [&] {
                    QVERIFY(QDir().rename(originalDir, movedDir));
                    QVERIFY(QFile::link(outsideDir, originalDir));
                });
            QVERIFY2(ok, qPrintable(error));
            QVERIFY(!QFileInfo::exists(outsideDir + "/pinned.qml"));
            QCOMPARE(readBytes(movedDir + "/pinned.qml"), fresh);
            QCOMPARE(QDir(movedDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden),
                     QStringList{"pinned.qml"});
        }
    }

    void trailingSlashPathsAndSymlinkBypass()
    {
        EnvGuard env;

        // 1. OMANEON_EFFECT_PATH=/link/ must still refuse import and delete through the symlink.
        {
            const QString realDir = freshSubdir("outside-slash");
            writeBytes(realDir + "/victim.qml", simpleEffect("Victim"));
            const QString linkParent = freshSubdir("link-slash-parent");
            const QString linkDir = linkParent + "/effects";
            QVERIFY(QFile::link(realDir, linkDir));

            env.set("OMANEON_EFFECT_PATH", (linkDir + "/").toUtf8());
            QCOMPARE(EffectRenderer::userEffectPath(), linkDir);
            QCOMPARE(EffectRenderer::effectPaths(), QStringList{linkDir});

            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            VirtualEnumerator enumerator;
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());

            QCOMPARE(rpc(socket, "effects.import", {
                         {"id", "injected"},
                         {"data", QString::fromLatin1(simpleEffect("Injected").toBase64())},
                         {"trust", true}
                     })["error"].toObject()["code"].toString(), QString("effect_io_error"));
            QVERIFY(!QFileInfo::exists(realDir + "/injected.qml"));

            QCOMPARE(rpc(socket, "effects.delete", {{"id", "victim"}})["error"].toObject()["code"].toString(),
                     QString("effect_io_error"));
            QVERIFY(QFileInfo::exists(realDir + "/victim.qml"));

            // Direct EffectFiles calls with trailing slashes and "/." also refuse symlinks.
            for (const QString &suffix : QStringList{"/", "///", "/."}) {
                QString code;
                QString err;
                QVERIFY(!EffectFiles::writeUserEffect(
                    linkDir + suffix, "direct", simpleEffect("Direct"), false, &code, &err));
                QCOMPARE(code, QString("effect_io_error"));
                bool notFound = false;
                QVERIFY(!EffectFiles::deleteUserEffect(
                    linkDir + suffix, "victim", &notFound, &code, &err));
                QVERIFY(!notFound);
                QCOMPARE(code, QString("effect_io_error"));
            }
            QVERIFY(!QFileInfo::exists(realDir + "/direct.qml"));
            QVERIFY(QFileInfo::exists(realDir + "/victim.qml"));
        }

        // 2. OMANEON_EFFECT_PATH=/realdir/ (regular directory with trailing slash) works end-to-end.
        {
            const QString realDir = freshSubdir("real-slash");
            env.set("OMANEON_EFFECT_PATH", (realDir + "/").toUtf8());
            QCOMPARE(EffectRenderer::userEffectPath(), realDir);

            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            VirtualEnumerator enumerator;
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());

            const QByteArray src = simpleEffect("Slash Real");
            const auto imp = rpc(socket, "effects.import", {
                {"id", "slash_real"},
                {"data", QString::fromLatin1(src.toBase64())},
                {"trust", true}
            });
            QVERIFY2(!imp.contains("error"), qPrintable(QJsonDocument(imp).toJson()));
            QCOMPARE(imp["result"].toObject()["user"].toBool(), true);
            QCOMPARE(readBytes(realDir + "/slash_real.qml"), src);
            QVERIFY(!rpc(socket, "effects.delete", {{"id", "slash_real"}}).contains("error"));
            QVERIFY(!QFileInfo::exists(realDir + "/slash_real.qml"));
        }

        // 3. OMANEON_CONFIG_DIR with a trailing slash works and still refuses a symlinked effects subdir.
        {
            const QString cfgDir = freshSubdir("cfg-slash");
            env.unset("OMANEON_EFFECT_PATH");
            env.set("OMANEON_CONFIG_DIR", (cfgDir + "/").toUtf8());
            QCOMPARE(HostConfig::directory(), cfgDir);
            QCOMPARE(EffectRenderer::userEffectPath(), cfgDir + "/effects");

            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            VirtualEnumerator enumerator;
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());

            const QByteArray src = simpleEffect("Cfg Slash");
            const auto imp = rpc(socket, "effects.import", {
                {"id", "cfg_slash"},
                {"data", QString::fromLatin1(src.toBase64())},
                {"trust", true}
            });
            QVERIFY2(!imp.contains("error"), qPrintable(QJsonDocument(imp).toJson()));
            QCOMPARE(imp["result"].toObject()["user"].toBool(), true);
            QCOMPARE(readBytes(cfgDir + "/effects/cfg_slash.qml"), src);
            QVERIFY(!rpc(socket, "effects.delete", {{"id", "cfg_slash"}}).contains("error"));
            QVERIFY(!QFileInfo::exists(cfgDir + "/effects/cfg_slash.qml"));
        }

        {
            const QString cfgDir = freshSubdir("cfg-slash-symlink");
            const QString outsideDir = freshSubdir("cfg-slash-outside");
            QVERIFY(QFile::link(outsideDir, cfgDir + "/effects"));
            env.unset("OMANEON_EFFECT_PATH");
            env.set("OMANEON_CONFIG_DIR", (cfgDir + "/").toUtf8());

            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            VirtualEnumerator enumerator;
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());

            QCOMPARE(rpc(socket, "effects.import", {
                         {"id", "blocked"},
                         {"data", QString::fromLatin1(simpleEffect("Blocked").toBase64())},
                         {"trust", true}
                     })["error"].toObject()["code"].toString(), QString("effect_io_error"));
            QVERIFY(!QFileInfo::exists(outsideDir + "/blocked.qml"));
        }
    }

    void inactiveReplaceValidatesRememberedValues()
    {
        EnvGuard env;
        const QString userDir = freshSubdir("user-inactive-remembered");
        env.set("OMANEON_EFFECT_PATH", userDir.toUtf8());

        const QByteArray goodV1 = R"QML(import QtQuick
Item {
    id: root
    readonly property string name: "Good Inactive v1"
    property string mode: "a"
    readonly property var parameters: [
        {property: "mode", label: "Mode", type: "combobox", default: "a", values: ["a", "b"]}
    ]
    Rectangle { anchors.fill: parent; color: "#114477" }
})QML";

        const QByteArray badWithRemembered = R"QML(import QtQuick
Item {
    id: root
    readonly property string name: "Bad Inactive v2"
    property string mode: "a"
    onModeChanged: { if (mode === "b") missingGlobal.explode(); }
    readonly property var parameters: [
        {property: "mode", label: "Mode", type: "combobox", default: "a", values: ["a", "b"]}
    ]
    Rectangle { anchors.fill: parent; color: "#771144" }
})QML";

        QTemporaryDir runtime("/tmp/omf.XXXXXX");
        VirtualEnumerator enumerator;
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());

        // Import goodV1, save remembered mode="b", then switch away so it is INACTIVE.
        QVERIFY(!rpc(socket, "effects.import", {
                     {"id", "dyn_inactive"},
                     {"data", QString::fromLatin1(goodV1.toBase64())},
                     {"trust", true}
                 }).contains("error"));
        QVERIFY(!rpc(socket, "effect.set", {
                     {"id", "dyn_inactive"},
                     {"parameters", QJsonObject{{"mode", "b"}}}
                 }).contains("error"));
        QVERIFY(!rpc(socket, "effect.set", {{"id", "solid"}}).contains("error"));

        const auto catalogBefore = rpc(socket, "effects.list")["result"].toArray();

        // Replacing the inactive effect with one that fails on remembered mode="b" must be rejected.
        const auto badReply = rpc(socket, "effects.import", {
            {"id", "dyn_inactive"},
            {"data", QString::fromLatin1(badWithRemembered.toBase64())},
            {"trust", true},
            {"replace", true}
        });
        QCOMPARE(badReply["error"].toObject()["code"].toString(), QString("invalid_effect"));
        QVERIFY2(badReply["error"].toObject()["message"].toString().contains("saved parameter values"),
                 qPrintable(badReply["error"].toObject()["message"].toString()));

        // Everything stays unchanged: file on disk, active effect, catalog, and selecting it still works.
        QCOMPARE(readBytes(userDir + "/dyn_inactive.qml"), goodV1);
        QCOMPARE(rpc(socket, "effect.get")["result"].toObject()["id"].toString(), QString("solid"));
        QCOMPARE(rpc(socket, "effects.list")["result"].toArray(), catalogBefore);

        const auto selected = rpc(socket, "effect.set", {{"id", "dyn_inactive"}});
        QVERIFY2(!selected.contains("error"), qPrintable(QJsonDocument(selected).toJson()));
        QCOMPARE(selected["result"].toObject()["parameters"].toArray().first().toObject()["value"].toString(),
                 QString("b"));
    }

    void importAndDeleteFlushStateImmediately()
    {
        EnvGuard env;
        const QString userDir = freshSubdir("user-flush");
        env.set("OMANEON_EFFECT_PATH", userDir.toUtf8());

        const QByteArray v1 = R"QML(import QtQuick
Item {
    id: root
    readonly property string name: "Flush v1"
    property real speed: 1
    property string mode: "a"
    property bool removed: false
    readonly property var parameters: [
        {property: "speed", label: "Speed", type: "number", default: 1, min: 0, max: 10, step: 1},
        {property: "mode", label: "Mode", type: "combobox", default: "a", values: ["a", "b"]},
        {property: "removed", label: "Removed", type: "boolean", default: false}
    ]
    Rectangle { anchors.fill: parent; color: "#aa2200" }
})QML";

        const QByteArray v2 = R"QML(import QtQuick
Item {
    id: root
    readonly property string name: "Flush v2"
    property real speed: 2
    property string mode: "a"
    readonly property var parameters: [
        {property: "speed", label: "Speed", type: "number", default: 2, min: 0, max: 5, step: 1},
        {property: "mode", label: "Mode", type: "combobox", default: "a", values: ["a", "b"]}
    ]
    Rectangle { anchors.fill: parent; color: "#00aa22" }
})QML";

        const QByteArray v3 = R"QML(import QtQuick
Item {
    id: root
    readonly property string name: "Flush v3"
    property real speed: 1
    readonly property var parameters: [
        {property: "speed", label: "Speed", type: "number", default: 1, min: 0, max: 1, step: 1}
    ]
    Rectangle { anchors.fill: parent; color: "#0022aa" }
})QML";

        const QString stateFile = m_configDir + "/state.json";
        VirtualEnumerator enumerator;

        // Seed state.json cleanly with active v1 having removed=true, speed=8, mode="b".
        {
            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QVERIFY(!rpc(socket, "effects.import", {
                         {"id", "flush_fx"},
                         {"data", QString::fromLatin1(v1.toBase64())},
                         {"trust", true}
                     }).contains("error"));
            QVERIFY(!rpc(socket, "effect.set", {
                         {"id", "flush_fx"},
                         {"parameters", QJsonObject{{"speed", 8}, {"mode", "b"}, {"removed", true}}}
                     }).contains("error"));
        }
        QVERIFY(QJsonDocument::fromJson(readBytes(stateFile)).object()["effects"]
                    .toObject()["flush_fx"].toObject().contains("removed"));

        // 1. Active replacement: state.json must be flushed BEFORE 500 ms debounce and BEFORE shutdown.
        QByteArray crashStateAfterActiveReplace;
        {
            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QCOMPARE(rpc(socket, "effect.get")["result"].toObject()["id"].toString(), QString("flush_fx"));

            const auto reply = rpc(socket, "effects.import", {
                {"id", "flush_fx"},
                {"data", QString::fromLatin1(v2.toBase64())},
                {"trust", true},
                {"replace", true}
            });
            QVERIFY2(!reply.contains("error"), qPrintable(QJsonDocument(reply).toJson()));

            // Snapshot state.json immediately while daemon is still alive (simulating crash before debounce).
            crashStateAfterActiveReplace = readBytes(stateFile);
            const auto savedFx = QJsonDocument::fromJson(crashStateAfterActiveReplace)
                                     .object()["effects"].toObject()["flush_fx"].toObject();
            QVERIFY(!savedFx.contains("removed"));
            QCOMPARE(savedFx["speed"].toDouble(), 2.0);
            QCOMPARE(savedFx["mode"].toString(), QString("b"));
        }

        // Boot a fresh daemon from that crash snapshot: must restore flush_fx, NOT fall back to solid.
        {
            EnvGuard crashEnv;
            const QString crashCfg = freshSubdir("crash-active");
            writeBytes(crashCfg + "/state.json", crashStateAfterActiveReplace);
            crashEnv.set("OMANEON_CONFIG_DIR", crashCfg.toUtf8());
            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            Daemon crashedRestart(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(crashedRestart.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QCOMPARE(rpc(socket, "effect.get")["result"].toObject()["id"].toString(), QString("flush_fx"));
        }

        // 2. Inactive replacement: switch to solid, persist, then replace inactive flush_fx with v3.
        {
            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QVERIFY(!rpc(socket, "effect.set", {{"id", "solid"}}).contains("error"));
        }

        QByteArray crashStateAfterInactiveReplace;
        {
            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());

            const auto reply = rpc(socket, "effects.import", {
                {"id", "flush_fx"},
                {"data", QString::fromLatin1(v3.toBase64())},
                {"trust", true},
                {"replace", true}
            });
            QVERIFY2(!reply.contains("error"), qPrintable(QJsonDocument(reply).toJson()));

            // Snapshot immediately before debounce/shutdown.
            crashStateAfterInactiveReplace = readBytes(stateFile);
            const auto savedEffects = QJsonDocument::fromJson(crashStateAfterInactiveReplace)
                                          .object()["effects"].toObject();
            QVERIFY(!savedEffects.contains("flush_fx"));
        }

        {
            EnvGuard crashEnv;
            const QString crashCfg = freshSubdir("crash-inactive");
            writeBytes(crashCfg + "/state.json", crashStateAfterInactiveReplace);
            crashEnv.set("OMANEON_CONFIG_DIR", crashCfg.toUtf8());
            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            Daemon crashedRestart(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(crashedRestart.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            const auto selected = rpc(socket, "effect.set", {{"id", "flush_fx"}});
            QVERIFY2(!selected.contains("error"), qPrintable(QJsonDocument(selected).toJson()));
        }

        // 3. Delete path: remembered values are flushed out of state.json immediately.
        {
            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QVERIFY(!rpc(socket, "effect.set", {
                         {"id", "flush_fx"},
                         {"parameters", QJsonObject{{"speed", 0}}}
                     }).contains("error"));
            QVERIFY(!rpc(socket, "effect.set", {{"id", "solid"}}).contains("error"));
        }
        QVERIFY(QJsonDocument::fromJson(readBytes(stateFile)).object()["effects"]
                    .toObject().contains("flush_fx"));

        {
            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());

            QVERIFY(!rpc(socket, "effects.delete", {{"id", "flush_fx"}}).contains("error"));
            const auto savedEffects = QJsonDocument::fromJson(readBytes(stateFile))
                                          .object()["effects"].toObject();
            QVERIFY(!savedEffects.contains("flush_fx"));
        }

        // 4. Delete revealing a bundled effect: filtered remembered values flush immediately too.
        const QByteArray shadowSolid = R"QML(import QtQuick
Item {
    id: root
    readonly property string name: "Shadow Solid"
    property color color: "#ffffff"
    property bool extra: false
    readonly property var parameters: [
        {property: "color", label: "Color", type: "color", default: "accent"},
        {property: "extra", label: "Extra", type: "boolean", default: false}
    ]
    Rectangle { anchors.fill: parent; color: root.color }
})QML";
        writeBytes(userDir + "/solid.qml", shadowSolid);
        {
            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QVERIFY(!rpc(socket, "effect.set", {
                         {"id", "solid"},
                         {"parameters", QJsonObject{{"color", "#112233"}, {"extra", true}}}
                     }).contains("error"));
            QVERIFY(!rpc(socket, "effect.set", {{"id", "rainbow"}}).contains("error"));
        }
        QVERIFY(QJsonDocument::fromJson(readBytes(stateFile)).object()["effects"]
                    .toObject()["solid"].toObject().contains("extra"));

        QByteArray crashStateAfterDeleteShadow;
        {
            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QVERIFY(!rpc(socket, "effects.delete", {{"id", "solid"}}).contains("error"));
            crashStateAfterDeleteShadow = readBytes(stateFile);
            const auto savedSolid = QJsonDocument::fromJson(crashStateAfterDeleteShadow)
                                        .object()["effects"].toObject()["solid"].toObject();
            QVERIFY(!savedSolid.contains("extra"));
            QCOMPARE(savedSolid["color"].toString(), QString("#112233"));
        }
        {
            EnvGuard crashEnv;
            const QString crashCfg = freshSubdir("crash-delete-shadow");
            writeBytes(crashCfg + "/state.json", crashStateAfterDeleteShadow);
            crashEnv.set("OMANEON_CONFIG_DIR", crashCfg.toUtf8());
            QTemporaryDir runtime("/tmp/omf.XXXXXX");
            Daemon crashedRestart(runtime.filePath("daemon.sock"), &enumerator, {});
            QString error;
            QVERIFY2(crashedRestart.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            const auto selected = rpc(socket, "effect.set", {{"id", "solid"}});
            QVERIFY2(!selected.contains("error"), qPrintable(QJsonDocument(selected).toJson()));
        }
    }

    void exportBrokenListedEffectsAndHealthyPrecedence()
    {
        EnvGuard env;
        const QString userDir = freshSubdir("user-export-broken");
        const QString bundledDir = freshSubdir("bundled-export-broken");
        const QByteArray brokenUserBytes = "import QtQuick\n// Broken user effect\nItem { syntax error";
        const QByteArray brokenBundledBytes = "import QtQuick\n// Broken bundled effect\nItem { syntax error";
        const QByteArray brokenSolidShadow = "import QtQuick\nItem { broken shadow of solid";
        const QByteArray brokenBig = "import QtQuick\nItem { broken\n// "
            + QByteArray(EffectFiles::MaxBytes, 'x');
        const QByteArray brokenBadUtf8("import QtQuick\n// \xff\xfe\nItem { broken");

        writeBytes(userDir + "/broken_user.qml", brokenUserBytes);
        writeBytes(userDir + "/solid.qml", brokenSolidShadow);
        writeBytes(userDir + "/broken_big.qml", brokenBig);
        writeBytes(userDir + "/broken_utf8.qml", brokenBadUtf8);
        writeBytes(bundledDir + "/broken_bundled.qml", brokenBundledBytes);

        env.set("OMANEON_EFFECT_PATH", (userDir + ":" + bundledDir).toUtf8());
        QTemporaryDir runtime(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/omf.XXXXXX");
        QVERIFY(runtime.isValid());
        VirtualEnumerator enumerator;
        Daemon daemon(runtime.filePath("omaneon/daemon.sock"), &enumerator, {});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());

        // 1. Broken listed user effect exports its exact source (via RPC and CLI).
        const auto userExp = rpc(socket, "effects.export", {{"id", "broken_user"}});
        QVERIFY2(!userExp.contains("error"), qPrintable(QJsonDocument(userExp).toJson()));
        QCOMPARE(QByteArray::fromBase64(userExp["result"].toObject()["data"].toString().toLatin1()),
                 brokenUserBytes);

        const QString outDir = freshSubdir("broken-exports");
        const QString cliOut = outDir + "/broken_user.qml";
        const auto cliRes = runCliBinary(binaryPath(), runtime.path(),
                                         {"effects", "export", "broken_user", cliOut});
        QVERIFY2(cliRes.exitCode == 0, qPrintable(QString::fromUtf8(cliRes.err)));
        QCOMPARE(readBytes(cliOut), brokenUserBytes);

        // 2. Broken listed bundled effect exports its exact source when no healthy entry exists.
        const auto bundledExp = rpc(socket, "effects.export", {{"id", "broken_bundled"}});
        QVERIFY2(!bundledExp.contains("error"), qPrintable(QJsonDocument(bundledExp).toJson()));
        QCOMPARE(QByteArray::fromBase64(bundledExp["result"].toObject()["data"].toString().toLatin1()),
                 brokenBundledBytes);

        // 3. Healthy entry still wins over a broken user shadow.
        const auto solidExp = rpc(socket, "effects.export", {{"id", "solid"}});
        QVERIFY2(!solidExp.contains("error"), qPrintable(QJsonDocument(solidExp).toJson()));
        QCOMPARE(QByteArray::fromBase64(solidExp["result"].toObject()["data"].toString().toLatin1()),
                 readBytes(":/effects/solid.qml"));

        // 4. Size and UTF-8 checks still apply to broken listed entries.
        const auto bigExp = rpc(socket, "effects.export", {{"id", "broken_big"}});
        QCOMPARE(bigExp["error"].toObject()["code"].toString(), QString("effect_io_error"));
        QVERIFY(bigExp["error"].toObject()["message"].toString().contains("256 KiB"));

        const auto utf8Exp = rpc(socket, "effects.export", {{"id", "broken_utf8"}});
        QCOMPARE(utf8Exp["error"].toObject()["code"].toString(), QString("effect_io_error"));
        QVERIFY(utf8Exp["error"].toObject()["message"].toString().contains("UTF-8"));

        // 5. Unknown ID still returns effect_not_found.
        QCOMPARE(rpc(socket, "effects.export", {{"id", "missing"}})["error"].toObject()["code"].toString(),
                 QString("effect_not_found"));
    }

    void maxLengthIdLifecycle()
    {
        EnvGuard env;
        const QString userDir = freshSubdir("user-max-id");
        env.set("OMANEON_EFFECT_PATH", userDir.toUtf8());

        // 251 bytes + ".qml" (4 bytes) = 255 bytes (POSIX NAME_MAX).
        const QString maxId = QStringLiteral("a") + QString(250, 'b');
        const QString tooLongId = QString(252, 'a');
        QCOMPARE(maxId.size(), EffectFiles::MaxIdLength);
        QCOMPARE((maxId + ".qml").toUtf8().size(), 255);
        QVERIFY(EffectFiles::validImportId(maxId));
        QVERIFY(EffectFiles::validDeleteId(maxId));
        QVERIFY(!EffectFiles::validImportId(tooLongId));
        QVERIFY(!EffectFiles::validDeleteId(tooLongId));

        QTemporaryDir runtime(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/omf.XXXXXX");
        QVERIFY(runtime.isValid());
        VirtualEnumerator enumerator;
        Daemon daemon(runtime.filePath("omaneon/daemon.sock"), &enumerator, {});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());

        const QByteArray v1 = simpleEffect("Max ID v1", "#335577");
        const QByteArray v2 = simpleEffect("Max ID v2", "#775533");

        // 1. Store at the 251-char limit and activate it.
        const auto imp1 = rpc(socket, "effects.import", {
            {"id", maxId},
            {"data", QString::fromLatin1(v1.toBase64())},
            {"trust", true}
        });
        QVERIFY2(!imp1.contains("error"), qPrintable(QJsonDocument(imp1).toJson()));
        QCOMPARE(readBytes(userDir + '/' + maxId + ".qml"), v1);
        QVERIFY(!rpc(socket, "effect.set", {{"id", maxId}}).contains("error"));

        // 2. Replace at the limit while active.
        const auto imp2 = rpc(socket, "effects.import", {
            {"id", maxId},
            {"data", QString::fromLatin1(v2.toBase64())},
            {"trust", true},
            {"replace", true}
        });
        QVERIFY2(!imp2.contains("error"), qPrintable(QJsonDocument(imp2).toJson()));
        QCOMPARE(readBytes(userDir + '/' + maxId + ".qml"), v2);
        QCOMPARE(QDir(userDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden),
                 QStringList{maxId + ".qml"});

        // 3. Export at the limit (including writing a 255-byte destination filename via CLI).
        const QString outDir = freshSubdir("max-id-export");
        const QString outFile = outDir + '/' + maxId + ".qml";
        const auto expRes = runCliBinary(binaryPath(), runtime.path(),
                                         {"effects", "export", maxId, outFile});
        QVERIFY2(expRes.exitCode == 0, qPrintable(QString::fromUtf8(expRes.err)));
        QCOMPARE(readBytes(outFile), v2);

        // 4. Delete at the limit.
        QVERIFY(!rpc(socket, "effect.set", {{"id", "solid"}}).contains("error"));
        const auto delRes = rpc(socket, "effects.delete", {{"id", maxId}});
        QVERIFY2(!delRes.contains("error"), qPrintable(QJsonDocument(delRes).toJson()));
        QVERIFY(!QFileInfo::exists(userDir + '/' + maxId + ".qml"));

        // 5. Longer than the limit fails with a clear error on both socket and CLI.
        const auto overReply = rpc(socket, "effects.import", {
            {"id", tooLongId},
            {"data", QString::fromLatin1(v1.toBase64())},
            {"trust", true}
        });
        QCOMPARE(overReply["error"].toObject()["code"].toString(), QString("invalid_params"));
        const QString overMsg = overReply["error"].toObject()["message"].toString();
        QVERIFY2(overMsg.contains("too long") && overMsg.contains("251"), qPrintable(overMsg));

        const QString srcFile = outDir + "/src.qml";
        writeBytes(srcFile, v1);
        const auto cliOver = runCliBinary(binaryPath(), runtime.path(),
                                          {"effects", "import", srcFile, "--as", tooLongId, "--trust"});
        QCOMPARE(cliOver.exitCode, 1);
        QVERIFY(!cliOver.err.isEmpty());
        QVERIFY(!QFileInfo::exists(userDir + '/' + tooLongId + ".qml"));
    }
};

int runEffectFileTests(int argc, char **argv)
{
    EffectFileTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "effect_file_tests.moc"
