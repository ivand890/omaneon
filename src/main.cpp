// omaneon — RGB lighting engine for Omarchy: effects, layout, device plugins.

#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QUrl>

#include "cli.h"
#include "daemon.h"
#include "daemonclient.h"
#include <QJsonDocument>
#include <QSocketNotifier>
#include <QTextStream>
#include <sys/signalfd.h>
#include <signal.h>
#include <unistd.h>
#include "theme.h"
#include "translator.h"

int main(int argc, char *argv[]) {
    QStringList arguments;
    for (int i = 1; i < argc; ++i) arguments.append(QString::fromLocal8Bit(argv[i]));
    const auto options = Cli::parse(arguments);
    if (options.command != Cli::Command::Window) {
        QCoreApplication app(argc, argv);
        app.setApplicationName("omaneon");
        app.setApplicationVersion(Cli::Version);
        QTextStream out(stdout), err(stderr);
        if (options.command == Cli::Command::Error) { err << options.error << Qt::endl; return 2; }
        if (options.command == Cli::Command::Help) {
            out << QObject::tr("Usage: omaneon [daemon | status [--json] | --help | --version]") << Qt::endl; return 0;
        }
        if (options.command == Cli::Command::Version) { out << Cli::Version << Qt::endl; return 0; }
        if (options.command == Cli::Command::Daemon) {
            if (::getuid() == 0) { err << QObject::tr("The daemon must not run as root.") << Qt::endl; return 1; }
            // Block termination before listening; signalfd delivers it safely in the event loop.
            sigset_t signalMask, oldMask;
            sigemptyset(&signalMask); sigaddset(&signalMask, SIGINT); sigaddset(&signalMask, SIGTERM);
            if (sigprocmask(SIG_BLOCK, &signalMask, &oldMask) != 0) {
                err << QObject::tr("Cannot block termination signals.") << Qt::endl; return 1;
            }
            const int fd = signalfd(-1, &signalMask, SFD_CLOEXEC | SFD_NONBLOCK);
            if (fd < 0) {
                err << QObject::tr("Cannot create termination signal descriptor.") << Qt::endl;
                sigprocmask(SIG_SETMASK, &oldMask, nullptr); return 1;
            }
            int result = 1;
            {
                QSocketNotifier notifier(fd, QSocketNotifier::Read);
                QObject::connect(&notifier, &QSocketNotifier::activated, &app, [&app, fd] {
                    signalfd_siginfo info {};
                    if (::read(fd, &info, sizeof(info)) == sizeof(info)) app.quit();
                });
                Daemon daemon(daemonSocketPath());
                QString error;
                if (daemon.start(&error)) result = app.exec();
                else err << error << Qt::endl;
            }
            ::close(fd); sigprocmask(SIG_SETMASK, &oldMask, nullptr);
            return result;
        }
        DaemonClient client(daemonSocketPath());
        QTimer deadline;
        deadline.setSingleShot(true);
        QObject::connect(&deadline, &QTimer::timeout, &app, [&] {
            err << QObject::tr("Daemon connection timed out.") << Qt::endl; app.exit(1);
        });
        QObject::connect(&client, &DaemonClient::connectionFailed, &app, [&](bool unavailable, const QString &message) {
            if (unavailable) {
                out << (options.json ? QStringLiteral("{\"running\":false}") : QObject::tr("Daemon is not running.")) << Qt::endl;
                app.exit(3);
            } else { err << message << Qt::endl; app.exit(1); }
        });
        bool requested = false;
        QObject::connect(&client, &DaemonClient::changed, &app, [&] {
            if (!client.connected() || requested) return;
            requested = true;
            deadline.stop();
            client.request("status", {}, [&](const QJsonObject &status, const QString &error) {
                if (!error.isEmpty()) { err << error << Qt::endl; app.exit(1); return; }
                auto object = status; object.insert("running", true);
                if (options.json) out << QJsonDocument(object).toJson(QJsonDocument::Compact) << Qt::endl;
                else out << QObject::tr("Daemon is running. Version: %1, PID: %2, uptime: %3 seconds")
                    .arg(status.value("version").toString()).arg(status.value("pid").toInteger()).arg(status.value("uptimeSeconds").toInteger()) << Qt::endl;
                app.exit(0);
            });
        });
        // Schedule connection so even immediate failures happen after exec starts.
        deadline.start(2000);
        QTimer::singleShot(0, &client, &DaemonClient::connectToDaemon);
        return app.exec();
    }
    QGuiApplication app(argc, argv);
    app.setApplicationName("omaneon");
    app.setApplicationVersion(Cli::Version);

    // Matches the window to omaneon.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon.
    app.setDesktopFileName("omaneon");
    app.setWindowIcon(QIcon::fromTheme("omaneon"));

    QQuickStyle::setStyle("Material");

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    DaemonClient client(daemonSocketPath());
    client.startMonitoring();

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("daemonClient", &client);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;

    return app.exec();
}
