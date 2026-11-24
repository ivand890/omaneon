// omaneon — RGB lighting engine for Omarchy: effects, layout, device plugins.

#include "cli.h"
#include "doctor.h"
#include "daemon.h"
#include "pipewireaudiosource.h"
#include "portalscreensource.h"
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
#include <cmath>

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
            for (const auto &value : status.value("conflicts").toArray()) {
                const auto conflict = value.toObject();
                out << QObject::tr("Warning: %1 (PID %2) may conflict with lighting.")
                    .arg(conflict.value("name").toString()).arg(conflict.value("pid").toInteger())
                    << Qt::endl;
            }
            if (status.value("idle").toBool()) {
                out << QObject::tr("Frame rate: idle on a static effect") << Qt::endl;
            } else {
                out << QObject::tr("Frame rate: target %1 fps, measured %2 fps")
                    .arg(status.value("fps").toInt())
                    .arg(status.value("measuredFps").toDouble(), 0, 'f', 1) << Qt::endl;
            }
            out << QObject::tr("Render: %1 ms").arg(status.value("renderMs").toDouble(), 0, 'f', 2)
                << Qt::endl;
            out << QObject::tr("Theme: %1").arg(status.value("theme").toString()) << Qt::endl;
            out << QObject::tr("Effect: %1, render backend: %2")
                .arg(status.value("effect").toString(), status.value("renderBackend").toString()) << Qt::endl;
            const auto audio = status.value("audio").toObject();
            const auto state = audio.value("state").toString();
            const QHash<QString, QString> audioLabels{
                {"inactive", QObject::tr("inactive")}, {"connecting", QObject::tr("connecting")},
                {"capturing", QObject::tr("capturing")}, {"silent", QObject::tr("silent")},
                {"no-sink", QObject::tr("no sink")}, {"unavailable", QObject::tr("unavailable")}};
            out << QObject::tr("Audio: %1").arg(audioLabels.value(state, state));
            if (!audio.value("error").toString().isEmpty()) {
                out << QObject::tr(" (%1)").arg(audio.value("error").toString());
            }
            out << Qt::endl;
            const auto screen = status.value("screen").toObject();
            const auto screenState = screen.value("state").toString();
            const QHash<QString, QString> screenLabels{
                {"inactive", QObject::tr("inactive")}, {"requesting", QObject::tr("requesting")},
                {"capturing", QObject::tr("capturing")}, {"denied", QObject::tr("denied")},
                {"unavailable", QObject::tr("unavailable")}};
            out << QObject::tr("Screen: %1").arg(screenLabels.value(screenState, screenState));
            const auto screenError = screen.value("error").toString();
            if (!screenError.isEmpty()) {
                out << QObject::tr(" (%1)").arg(screenError);
            }
            out << Qt::endl;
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
                << device.value("state").toString() << '\t' << device.value("ledCount").toInt()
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
                if (options.json) {
                    out << document.toJson(QJsonDocument::Compact);
                } else {
                    out << Cli::humanEffect(value);
                }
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
                    QTextStream(stdout) << (options.json
                        ? QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact))
                        : Cli::humanEffect(state)) << Qt::endl;
                    app.exit(0);
                });
            });
    });
    deadline.start(6000);
    QTimer::singleShot(0, &client, &DaemonClient::connectToDaemon);
    return app.exec();
}

int deviceCommand(QCoreApplication &app, const Cli::Options &options)
{
    DaemonClient client(daemonSocketPath());
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &app, [&] {
        QTextStream(stderr) << QObject::tr("Daemon connection timed out.") << Qt::endl;
        app.exit(1);
    });
    QObject::connect(&client, &DaemonClient::connectionFailed, &app,
        [&](bool unavailable, const QString &message) {
            QTextStream(stderr) << message << Qt::endl;
            app.exit(unavailable ? 3 : 1);
        });
    bool requested = false;
    QObject::connect(&client, &DaemonClient::changed, &app, [&] {
        if (!client.connected() || requested) {
            return;
        }
        requested = true;
        Cli::requestDevice(&client, options, [&](const QJsonObject &device, const QString &error) {
            if (!error.isEmpty()) {
                QTextStream(stderr) << error << Qt::endl;
                app.exit(1);
                return;
            }
            QTextStream(stdout) << (options.json
                ? QString::fromUtf8(QJsonDocument(device).toJson(QJsonDocument::Compact))
                : Cli::humanDevice(device)) << Qt::endl;
            app.exit(0);
        });
    });
    deadline.start(6000);
    QTimer::singleShot(0, &client, &DaemonClient::connectToDaemon);
    return app.exec();
}

int outputCommand(QCoreApplication &app, const Cli::Options &options)
{
    if (options.device.isEmpty()) {
        QJsonObject values;
        QString error;
        Cli::outputValues(options, &values, &error);
        return sendOneRequest(app, values.isEmpty() ? "output.get" : "output.set", values,
            options.json, [&](const QJsonValue &value, QTextStream &out) {
                out << (options.json
                    ? QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact)) + '\n'
                    : Cli::humanOutput(value.toObject()));
            });
    }
    DaemonClient client(daemonSocketPath());
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &app, [&] { app.exit(1); });
    QObject::connect(&client, &DaemonClient::connectionFailed, &app,
        [&](bool unavailable, const QString &message) {
            QTextStream(stderr) << message << Qt::endl;
            app.exit(unavailable ? 3 : 1);
        });
    bool requested = false;
    QObject::connect(&client, &DaemonClient::changed, &app, [&] {
        if (!client.connected() || requested) {
            return;
        }
        requested = true;
        client.requestValue("devices.list", {}, [&](const QJsonValue &result, const QString &failure) {
            QString error = failure;
            QStringList ids;
            for (const auto &device : result.toArray()) {
                ids.append(device.toObject().value("id").toString());
            }
            const auto id = Cli::resolveDevice(options.device, ids, &error);
            if (!error.isEmpty()) {
                QTextStream(stderr) << error << Qt::endl;
                app.exit(1);
                return;
            }
            QJsonObject values;
            Cli::outputValues(options, &values, &error);
            const bool update = !values.isEmpty();
            if (update) {
                values.insert("device", id);
            }
            client.request(update ? "output.set" : "output.get", values,
                [&](const QJsonObject &output, const QString &failure) {
                    if (!failure.isEmpty()) {
                        QTextStream(stderr) << failure << Qt::endl;
                        app.exit(1);
                        return;
                    }
                    QTextStream(stdout) << (options.json
                        ? QString::fromUtf8(QJsonDocument(output).toJson(QJsonDocument::Compact)) + '\n'
                        : Cli::humanOutput(output));
                    app.exit(0);
                });
        });
    });
    deadline.start(6000);
    QTimer::singleShot(0, &client, &DaemonClient::connectToDaemon);
    return app.exec();
}

int layoutCommand(QCoreApplication &app, const Cli::Options &options)
{
    DaemonClient client(daemonSocketPath());
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &app, [&] { app.exit(1); });
    QObject::connect(&client, &DaemonClient::connectionFailed, &app,
        [&](bool unavailable, const QString &message) {
            QTextStream(stderr) << message << Qt::endl;
            app.exit(unavailable ? 3 : 1);
        });
    bool requested = false;
    const auto print = [&](const QJsonObject &layout) {
        QTextStream out(stdout);
        if (options.json) {
            out << QJsonDocument(layout).toJson(QJsonDocument::Compact) << Qt::endl;
            return;
        }
        out << QObject::tr("DEVICE\tX\tY\tWIDTH\tHEIGHT\tROTATION\tAUTOMATIC") << Qt::endl;
        for (auto it = layout.begin(); it != layout.end(); ++it) {
            const auto p = it.value().toObject();
            out << it.key();
            for (const auto &field : {"x", "y", "width", "height", "rotation"}) {
                out << '\t' << p.value(field).toDouble();
            }
            out << '\t' << (p.value("automatic").toBool() ? QObject::tr("yes") : QObject::tr("no"));
            out << Qt::endl;
        }
    };
    QObject::connect(&client, &DaemonClient::changed, &app, [&] {
        if (!client.connected() || requested) {
            return;
        }
        requested = true;
        client.request("layout.get", {}, [&](const QJsonObject &layout, const QString &failure) {
            QString error = failure;
            QString id;
            if (!options.device.isEmpty() && error.isEmpty()) {
                id = Cli::resolveDevice(options.device, layout.keys(), &error);
            }
            QJsonObject params;
            if (!id.isEmpty()) {
                params.insert("id", id);
            }
            if (!options.reset && !options.assignments.isEmpty() && error.isEmpty()) {
                auto placement = layout.value(id).toObject();
                placement.remove("automatic");
                placement.remove("name");
                placement.remove("connected");
                for (const auto &assignment : options.assignments) {
                    const auto name = assignment.section('=', 0, 0);
                    bool ok = false;
                    const double value = assignment.section('=', 1).toDouble(&ok);
                    if (!placement.contains(name) || !ok || !std::isfinite(value)) {
                        error = QObject::tr("Invalid placement assignment: %1").arg(assignment);
                        break;
                    }
                    placement.insert(name, value);
                }
                params.insert("placement", placement);
            }
            if (!error.isEmpty()) {
                QTextStream(stderr) << error << Qt::endl;
                app.exit(1);
                return;
            }
            if (!options.reset && options.assignments.isEmpty()) {
                print(layout);
                app.exit(0);
                return;
            }
            client.request(options.reset ? "layout.reset" : "layout.set", params,
                [&](const QJsonObject &, const QString &error) {
                    if (!error.isEmpty()) {
                        QTextStream(stderr) << error << Qt::endl;
                        app.exit(1);
                        return;
                    }
                    client.request("layout.get", {}, [&](const QJsonObject &value, const QString &error) {
                        if (!error.isEmpty()) {
                            QTextStream(stderr) << error << Qt::endl;
                            app.exit(1);
                            return;
                        }
                        print(value);
                        app.exit(0);
                    });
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
        daemon.setAudioSource(std::make_unique<PipeWireAudioSource>());
        daemon.setScreenSource(std::make_unique<PortalScreenSource>());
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
    case Cli::Command::Doctor:
        return Doctor::run(options.json);
    case Cli::Command::Status:
        return statusCommand(app, options);
    case Cli::Command::Theme:
        return sendOneRequest(app, "theme.get", {}, options.json,
                              [&](const QJsonValue &value, QTextStream &out) {
            if (options.json) {
                out << QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact) << Qt::endl;
            } else {
                auto colors = value.toObject();
                const auto palette = colors.take("palette").toObject();
                for (auto it = palette.begin(); it != palette.end(); ++it) {
                    colors.insert(it.key(), it.value());
                }
                for (auto it = colors.begin(); it != colors.end(); ++it) {
                    out << it.key() << " = " << it.value().toString() << Qt::endl;
                }
            }
        });
    case Cli::Command::Devices:
        return devicesCommand(app, options);
    case Cli::Command::Device:
        return deviceCommand(app, options);
    case Cli::Command::Effects:
    case Cli::Command::Effect:
        return effectCommand(app, options);
    case Cli::Command::Output:
        return outputCommand(app, options);
    case Cli::Command::Layout:
        return layoutCommand(app, options);
    case Cli::Command::Color:
        return colorCommand(app, options);
    case Cli::Command::Help:
        QTextStream(stdout) << QObject::tr("Usage: omaneon [doctor [--json] | daemon | status [--json] | devices [--json] | "
                                          "device <device-id> [name=value ...] [--json] | "
                                          "theme [--json] | color [#rrggbb] [--json] | effects [--json] | "
                                          "effect [id] [name=value ...] [--json] | "
                                          "output [--device id] [gamma=value saturation=value brightness=value "
                                          "red=value green=value blue=value] [--json] | "
                                          "layout [reset] [device-id] [field=value ...] [--json] | "
                                          "--help | --version]") << Qt::endl;
        return 0;
    case Cli::Command::Version:
        QTextStream(stdout) << Cli::Version << Qt::endl;
        return 0;
    default:
        QTextStream(stderr) << options.error << Qt::endl;
        return 2;
    }
}
