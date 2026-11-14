// omaneon — RGB lighting engine for Omarchy: effects, layout, device plugins.

#include "cli.h"
#include "daemon.h"
#include "daemonclient.h"
#include "theme.h"
#include "translator.h"
#include <QGuiApplication>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QSocketNotifier>
#include <QTextStream>
#include <QUrl>
#include <signal.h>
#include <sys/signalfd.h>
#include <unistd.h>

namespace {
using Printer = std::function<void(const QJsonValue &, QTextStream &)>;

int sendOneRequest(QCoreApplication &app, const QString &method, const QJsonObject &params,
                   bool json, const Printer &print)
{
    QTextStream out(stdout);
    QTextStream err(stderr);
    DaemonClient client(daemonSocketPath());
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &app, [&] {
        err << QObject::tr("Daemon connection timed out.") << Qt::endl;
        app.exit(1);
    });
    QObject::connect(&client, &DaemonClient::connectionFailed, &app,
                     [&](bool unavailable, const QString &message) {
        if (unavailable) {
            out << (json ? QStringLiteral("{\"running\":false}")
                         : QObject::tr("Daemon is not running.")) << Qt::endl;
            app.exit(3);
        } else {
            err << message << Qt::endl;
            app.exit(1);
        }
    });
    bool requested = false;
    QObject::connect(&client, &DaemonClient::changed, &app, [&] {
        if (!client.connected() || requested) {
            return;
        }
        requested = true;
        deadline.stop();
        client.requestValue(method, params, [&](const QJsonValue &value, const QString &error) {
            if (!error.isEmpty()) {
                err << error << Qt::endl;
                app.exit(1);
                return;
            }
            print(value, out);
            app.exit(0);
        });
    });
    // Immediate connection failures must arrive after exec starts.
    deadline.start(2000);
    QTimer::singleShot(0, &client, &DaemonClient::connectToDaemon);
    return app.exec();
}

int statusCommand(QCoreApplication &app, const Cli::Options &options)
{
    return sendOneRequest(app, "status", {}, options.json, [&](const QJsonValue &value, QTextStream &out) {
        auto status = value.toObject();
        status.insert("running", true);
        if (options.json) {
            out << QJsonDocument(status).toJson(QJsonDocument::Compact) << Qt::endl;
        } else {
            out << QObject::tr("Daemon is running. Version: %1, PID: %2, uptime: %3 seconds")
                .arg(status.value("version").toString()).arg(status.value("pid").toInteger())
                .arg(status.value("uptimeSeconds").toInteger()) << Qt::endl;
            out << QObject::tr("Effect: %1, render backend: %2")
                .arg(status.value("effect").toString(), status.value("renderBackend").toString()) << Qt::endl;
        }
    });
}

int devicesCommand(QCoreApplication &app, const Cli::Options &options)
{
    return sendOneRequest(app, "devices.list", {}, options.json,
                          [&](const QJsonValue &value, QTextStream &out) {
        if (options.json) {
            out << QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact) << Qt::endl;
            return;
        }
        out << QObject::tr("ID\tNAME\tSTATE\tLEDS\tERROR") << Qt::endl;
        for (const auto &item : value.toArray()) {
            const auto device = item.toObject();
            out << device.value("id").toString() << '\t' << device.value("name").toString() << '\t'
                << device.value("state").toString() << '\t' << device.value("leds").toArray().size()
                << '\t' << device.value("error").toString() << Qt::endl;
        }
    });
}

int colorCommand(QCoreApplication &app, const Cli::Options &options)
{
    const bool setting = !options.color.isEmpty();
    const QJsonObject params = setting ? QJsonObject{{"color", options.color}} : QJsonObject{};
    return sendOneRequest(app, setting ? "color.set" : "color.get", params, options.json,
                          [&](const QJsonValue &value, QTextStream &out) {
        if (options.json) {
            out << QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact) << Qt::endl;
        } else {
            out << value.toObject().value("color").toString() << Qt::endl;
        }
    });
}

int effectCommand(QCoreApplication &app, const Cli::Options &options)
{
    if (options.command == Cli::Command::Effects || (options.effect.isEmpty()
        && options.assignments.isEmpty())) {
        return sendOneRequest(app, options.command == Cli::Command::Effects ? "effects.list" : "effect.get",
            {}, options.json, [&](const QJsonValue &value, QTextStream &out) {
                const QJsonDocument document = value.isArray() ? QJsonDocument(value.toArray())
                    : QJsonDocument(value.toObject());
                out << document.toJson(options.json ? QJsonDocument::Compact : QJsonDocument::Indented);
                out << Qt::endl;
            });
    }
    DaemonClient client(daemonSocketPath());
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &app, [&] {
        QTextStream(stderr) << QObject::tr("Daemon connection timed out.") << Qt::endl;
        app.exit(1);
    });
    QObject::connect(&client, &DaemonClient::connectionFailed, &app,
        [&](bool unavailable, const QString &message) {
            QTextStream(stderr) << (unavailable ? QObject::tr("Daemon is not running.") : message)
                                << Qt::endl;
            app.exit(unavailable ? 3 : 1);
        });
    bool requested = false;
    QObject::connect(&client, &DaemonClient::changed, &app, [&] {
        if (!client.connected() || requested) {
            return;
        }
        requested = true;
        client.requestValue(options.effect.isEmpty() ? "effect.get" : "effects.list", {},
            [&](const QJsonValue &result, const QString &failure) {
                QJsonArray specs;
                bool found = options.effect.isEmpty();
                if (found) {
                    specs = result.toObject().value("parameters").toArray();
                } else {
                    for (const auto &value : result.toArray()) {
                        const auto entry = value.toObject();
                        if (entry.value("id") == options.effect && entry.value("error").toString().isEmpty()) {
                            found = true;
                            specs = entry.value("parameters").toArray();
                        }
                    }
                }
                QString error = failure;
                QJsonObject values;
                if (!found || !error.isEmpty()
                    || !Cli::typedValues(options.assignments, specs, &values, &error)) {
                    QTextStream(stderr) << (error.isEmpty() ? QObject::tr("Unknown or rejected effect.")
                                                          : error) << Qt::endl;
                    app.exit(1);
                    return;
                }
                QJsonObject params{{"parameters", values}};
                if (!options.effect.isEmpty()) {
                    params.insert("id", options.effect);
                }
                client.request("effect.set", params, [&](const QJsonObject &state, const QString &error) {
                    if (!error.isEmpty()) {
                        QTextStream(stderr) << error << Qt::endl;
                        app.exit(1);
                        return;
                    }
                    QTextStream(stdout) << QJsonDocument(state).toJson(QJsonDocument::Compact) << Qt::endl;
                    app.exit(0);
                });
            });
    });
    deadline.start(6000);
    QTimer::singleShot(0, &client, &DaemonClient::connectToDaemon);
    return app.exec();
}

int daemonCommand(QCoreApplication &app)
{
    QTextStream err(stderr);
    if (::getuid() == 0) {
        err << QObject::tr("The daemon must not run as root.") << Qt::endl;
        return 1;
    }
    // Workers inherit this mask; only signalfd consumes termination signals.
    sigset_t signalMask;
    sigset_t oldMask;
    sigemptyset(&signalMask);
    sigaddset(&signalMask, SIGINT);
    sigaddset(&signalMask, SIGTERM);
    if (sigprocmask(SIG_BLOCK, &signalMask, &oldMask) != 0) {
        err << QObject::tr("Cannot block termination signals.") << Qt::endl;
        return 1;
    }
    const int fd = signalfd(-1, &signalMask, SFD_CLOEXEC | SFD_NONBLOCK);
    if (fd < 0) {
        err << QObject::tr("Cannot create termination signal descriptor.") << Qt::endl;
        sigprocmask(SIG_SETMASK, &oldMask, nullptr);
        return 1;
    }
    int result = 1;
    {
        QSocketNotifier notifier(fd, QSocketNotifier::Read);
        QObject::connect(&notifier, &QSocketNotifier::activated, &app, [&app, fd] {
            signalfd_siginfo info {};
            if (::read(fd, &info, sizeof(info)) == sizeof(info)) {
                app.quit();
            }
        });
        Daemon daemon(daemonSocketPath());
        QString error;
        if (daemon.start(&error)) {
            result = app.exec();
        } else {
            err << error << Qt::endl;
        }
    }
    ::close(fd);
    sigprocmask(SIG_SETMASK, &oldMask, nullptr);
    return result;
}

int windowCommand(int argc, char *argv[])
{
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
}

int main(int argc, char *argv[])
{
    QStringList arguments;
    for (int i = 1; i < argc; ++i) {
        arguments.append(QString::fromLocal8Bit(argv[i]));
    }
    const auto options = Cli::parse(arguments);
    if (options.command == Cli::Command::Window) {
        return windowCommand(argc, argv);
    }
    if (options.command == Cli::Command::Daemon) {
        if (!qEnvironmentVariableIsSet("WAYLAND_DISPLAY") && !qEnvironmentVariableIsSet("DISPLAY")
            && !qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) {
            qputenv("QT_QPA_PLATFORM", "offscreen");
        }
        // GUI platform initialization can create threads; block signals before they inherit the mask.
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGINT);
        sigaddset(&mask, SIGTERM);
        if (sigprocmask(SIG_BLOCK, &mask, nullptr) != 0) {
            QTextStream(stderr) << QObject::tr("Cannot block termination signals.") << Qt::endl;
            return 1;
        }
        QGuiApplication app(argc, argv);
        app.setQuitOnLastWindowClosed(false);
        app.setApplicationName("omaneon");
        app.setApplicationVersion(Cli::Version);
        return daemonCommand(app);
    }
    QCoreApplication app(argc, argv);
    app.setApplicationName("omaneon");
    app.setApplicationVersion(Cli::Version);
    switch (options.command) {
    case Cli::Command::Daemon:
        return daemonCommand(app);
    case Cli::Command::Status:
        return statusCommand(app, options);
    case Cli::Command::Devices:
        return devicesCommand(app, options);
    case Cli::Command::Effects:
    case Cli::Command::Effect:
        return effectCommand(app, options);
    case Cli::Command::Color:
        return colorCommand(app, options);
    case Cli::Command::Help:
        QTextStream(stdout) << QObject::tr("Usage: omaneon [daemon | status [--json] | devices [--json] | "
                                          "color [#rrggbb] [--json] | effects [--json] | "
                                          "effect [id] [name=value ...] [--json] | --help | --version]") << Qt::endl;
        return 0;
    case Cli::Command::Version:
        QTextStream(stdout) << Cli::Version << Qt::endl;
        return 0;
    default:
        QTextStream(stderr) << options.error << Qt::endl;
        return 2;
    }
}
