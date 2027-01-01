// omaneon — RGB lighting engine for Omarchy: effects, layout, device plugins.

#include "cli.h"
#include "doctor.h"
#include "daemon.h"
#include "effectfiles.h"
#include "pipewireaudiosource.h"
#include "portalscreensource.h"
#include "daemonclient.h"
#include "shape.h"
#include "theme.h"
#include "translator.h"
#include <QFileInfo>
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
            out << Cli::humanStatus(status) << Qt::flush;
        }
    });
}

int profileCommand(QCoreApplication &app, const Cli::Options &options)
{
    return sendOneRequest(app, "profile." + options.profileAction, options.profileParams,
                          options.json, [&](const QJsonValue &value, QTextStream &out) {
        const auto result = value.toObject();
        if (options.json) {
            out << QJsonDocument(result).toJson(QJsonDocument::Compact) << Qt::endl;
            return;
        }
        const auto active = result.value("activeProfile").toObject().value("id");
        const auto profiles = result.value("profiles").toArray();
        if (profiles.isEmpty()) {
            out << QObject::tr("No profiles.") << Qt::endl;
        }
        for (const auto &entry : profiles) {
            const auto profile = entry.toObject();
            const bool selected = profile.value("id") == active;
            out << (selected ? "* " : "  ") << profile.value("name").toString();
            if (selected && result.value("unsavedChanges").toBool()) {
                out << QObject::tr(" (unsaved changes)");
            }
            out << Qt::endl;
        }
    });
}

int identifyCommand(QCoreApplication &app, const Cli::Options &options)
{
    if (options.stop) {
        return sendOneRequest(app, "identify.stop", {}, options.json,
                              [&](const QJsonValue &value, QTextStream &out) {
            if (options.json) {
                out << QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact) << Qt::endl;
            } else {
                out << Cli::humanIdentify(value.toObject()) << Qt::flush;
            }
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
        client.requestValue("devices.list", {}, [&](const QJsonValue &result, const QString &failure) {
            if (!failure.isEmpty()) {
                QTextStream(stderr) << failure << Qt::endl;
                app.exit(1);
                return;
            }
            QStringList ids;
            for (const auto &entry : result.toArray()) {
                ids.append(entry.toObject().value("id").toString());
            }
            QString error;
            const auto id = Cli::resolveDevice(options.device, ids, &error);
            if (!error.isEmpty()) {
                QTextStream(stderr) << error << Qt::endl;
                app.exit(1);
                return;
            }
            QJsonObject target{{"id", id}};
            if (!options.zone.isEmpty()) {
                target.insert("zone", options.zone);
            }
            client.request("identify.start", {{"targets", QJsonArray{target}}},
                [&](const QJsonObject &reply, const QString &err) {
                    if (!err.isEmpty()) {
                        QTextStream(stderr) << err << Qt::endl;
                        app.exit(1);
                        return;
                    }
                    QTextStream(stdout) << (options.json
                        ? QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact)) + '\n'
                        : Cli::humanIdentify(reply)) << Qt::flush;
                    app.exit(0);
                });
        });
    });
    deadline.start(6000);
    QTimer::singleShot(0, &client, &DaemonClient::connectToDaemon);
    return app.exec();
}

int devicesCommand(QCoreApplication &app, const Cli::Options &options)
{
    return sendOneRequest(app, "devices.list", {}, options.json,
                          [&](const QJsonValue &value, QTextStream &out) {
        if (options.json) {
            out << QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact) << Qt::endl;
            return;
        }
        out << Cli::humanDevices(value.toArray()) << Qt::flush;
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

int effectsFileCommand(QCoreApplication &app, const Cli::Options &options)
{
    QTextStream in(stdin);
    QTextStream out(stdout);
    QTextStream err(stderr);
    QString method;
    QJsonObject params;
    if (options.effectsAction == Cli::EffectsAction::Import) {
        const bool interactive = ::isatty(STDIN_FILENO) != 0 && ::isatty(STDERR_FILENO) != 0;
        if (!options.trust && (options.json || !interactive)) {
            EffectFiles::confirmImport({}, options.effectFile, false, options.json, interactive, in, err);
            return 1;
        }
        const QString id = options.effectAs.isEmpty()
            ? EffectFiles::deriveIdFromPath(options.effectFile)
            : options.effectAs;
        if (!EffectFiles::validImportId(id)) {
            err << QObject::tr("Invalid effect ID: %1. Use ASCII letters, digits, '-' and '_', starting with a letter or digit.")
                       .arg(id);
            if (options.effectAs.isEmpty()) {
                err << ' ' << QObject::tr("Use --as <id> to choose a valid ID.");
            }
            err << Qt::endl;
            return 1;
        }
        QByteArray bytes;
        QString fileError;
        if (!EffectFiles::readSourceFile(options.effectFile, &bytes, &fileError)) {
            err << fileError << Qt::endl;
            return 1;
        }
        if (!EffectFiles::confirmImport(id, options.effectFile, options.trust, options.json,
                                        interactive, in, err)) {
            return 1;
        }
        method = QStringLiteral("effects.import");
        params = QJsonObject{
            {"id", id},
            {"data", QString::fromLatin1(bytes.toBase64())},
            {"trust", true},
            {"replace", options.replace}
        };
    } else if (options.effectsAction == Cli::EffectsAction::Export) {
        method = QStringLiteral("effects.export");
        params = QJsonObject{{"id", options.effect}};
    } else {
        method = QStringLiteral("effects.delete");
        params = QJsonObject{{"id", options.effect}};
    }

    DaemonClient client(daemonSocketPath());
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &app, [&] {
        err << QObject::tr("Daemon connection timed out.") << Qt::endl;
        app.exit(1);
    });
    QObject::connect(&client, &DaemonClient::connectionFailed, &app,
                     [&](bool unavailable, const QString &message) {
        err << (unavailable ? QObject::tr("Daemon is not running.") : message) << Qt::endl;
        app.exit(unavailable ? 3 : 1);
    });
    bool requested = false;
    QObject::connect(&client, &DaemonClient::changed, &app, [&] {
        if (!client.connected() || requested) {
            return;
        }
        requested = true;
        deadline.stop();
        client.request(method, params, [&](const QJsonObject &result, const QString &error) {
            if (!error.isEmpty()) {
                err << error << Qt::endl;
                app.exit(1);
                return;
            }
            if (options.effectsAction == Cli::EffectsAction::Import) {
                if (options.json) {
                    out << QJsonDocument(result).toJson(QJsonDocument::Compact) << Qt::endl;
                } else {
                    out << QObject::tr("Imported effect %1.").arg(result.value("id").toString())
                        << Qt::endl;
                }
            } else if (options.effectsAction == Cli::EffectsAction::Export) {
                QByteArray bytes;
                QString decodeError;
                if (!EffectFiles::decodeBase64Source(result.value("data").toString(), &bytes, &decodeError)) {
                    err << decodeError << Qt::endl;
                    app.exit(1);
                    return;
                }
                QString writeError;
                if (!EffectFiles::writeExportFile(options.effectFile, bytes, options.replace, &writeError)) {
                    err << writeError << Qt::endl;
                    app.exit(1);
                    return;
                }
                const QString id = result.value("id").toString();
                if (options.json) {
                    out << QJsonDocument(QJsonObject{
                               {"id", id},
                               {"path", QFileInfo(options.effectFile).absoluteFilePath()}
                           }).toJson(QJsonDocument::Compact)
                        << Qt::endl;
                } else {
                    out << QObject::tr("Exported effect %1 to %2.").arg(id, options.effectFile)
                        << Qt::endl;
                }
            } else {
                const QString id = result.value("id").toString();
                if (options.json) {
                    out << QJsonDocument(result).toJson(QJsonDocument::Compact) << Qt::endl;
                } else {
                    out << QObject::tr("Deleted effect %1.").arg(id) << Qt::endl;
                }
            }
            app.exit(0);
        }, 5000);
    });
    deadline.start(2000);
    QTimer::singleShot(0, &client, &DaemonClient::connectToDaemon);
    return app.exec();
}

int effectCommand(QCoreApplication &app, const Cli::Options &options)
{
    if (options.command == Cli::Command::Effects
        && options.effectsAction != Cli::EffectsAction::List) {
        return effectsFileCommand(app, options);
    }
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
    const auto printZones = [&](const QJsonObject &zones) {
        QTextStream out(stdout);
        if (options.json) {
            out << QJsonDocument(zones).toJson(QJsonDocument::Compact) << Qt::endl;
            return;
        }
        out << Cli::humanLayoutZones(zones) << Qt::flush;
    };
    const auto printShapes = [&](const QJsonObject &shapes) {
        QTextStream out(stdout);
        if (options.json) {
            out << QJsonDocument(shapes).toJson(QJsonDocument::Compact) << Qt::endl;
            return;
        }
        out << Cli::humanLayoutShapes(shapes) << Qt::flush;
    };
    const auto shapeOrLine = [](const QJsonObject &entry) {
        return entry.contains("shape") ? entry.value("shape").toObject() : Shape{}.toJson();
    };
    const auto fail = [&](const QString &message) {
        QTextStream(stderr) << message << Qt::endl;
        app.exit(1);
    };
    QObject::connect(&client, &DaemonClient::changed, &app, [&] {
        if (!client.connected() || requested) {
            return;
        }
        requested = true;
        if (options.layoutAction == Cli::LayoutAction::Zones && options.device.isEmpty()) {
            client.request("layout.zones", {}, [&](const QJsonObject &zones, const QString &failure) {
                if (!failure.isEmpty()) {
                    fail(failure);
                    return;
                }
                printZones(zones);
                app.exit(0);
            });
            return;
        }
        if (options.layoutAction == Cli::LayoutAction::Shape) {
            client.request("layout.get", {{"includeZones", true}},
                [&](const QJsonObject &layout, const QString &failure) {
                    if (!failure.isEmpty()) {
                        fail(failure);
                        return;
                    }
                    client.request("layout.zones", {},
                        [&, layout](const QJsonObject &zones, const QString &zoneFailure) {
                            if (!zoneFailure.isEmpty()) {
                                fail(zoneFailure);
                                return;
                            }
                            QStringList ids = layout.keys();
                            for (const auto &key : zones.keys()) {
                                if (!ids.contains(key)) {
                                    ids.append(key);
                                }
                            }
                            const auto deviceZoneShapes = [&](const QString &deviceId) {
                                QJsonObject map;
                                for (const auto &entry : zones.value(deviceId).toObject().value("zones").toArray()) {
                                    const auto zone = entry.toObject();
                                    map.insert(zone.value("id").toString(), shapeOrLine(zone));
                                }
                                return map;
                            };
                            const auto deviceShapes = [&](const QString &deviceId) -> QJsonObject {
                                const auto map = deviceZoneShapes(deviceId);
                                // A remembered zone layout can outlive the plugin's last zone.
                                if (map.isEmpty()) {
                                    return {{"shape", shapeOrLine(layout.value(deviceId).toObject())}};
                                }
                                return {{"zones", map}};
                            };
                            if (!options.shapeSet && options.device.isEmpty()) {
                                QJsonObject all;
                                for (const auto &deviceId : ids) {
                                    all.insert(deviceId, deviceShapes(deviceId));
                                }
                                printShapes(all);
                                app.exit(0);
                                return;
                            }
                            QString error;
                            const auto id = Cli::resolveDevice(options.device, ids, &error);
                            if (!error.isEmpty()) {
                                fail(error);
                                return;
                            }
                            if (!options.shapeSet) {
                                if (!options.zone.isEmpty()) {
                                    const auto zoneMap = deviceZoneShapes(id);
                                    if (zoneMap.isEmpty()) {
                                        fail(QObject::tr("Device does not declare zones."));
                                        return;
                                    }
                                    if (!zoneMap.contains(options.zone)) {
                                        fail(QObject::tr("Unknown zone: %1").arg(options.zone));
                                        return;
                                    }
                                    printShapes({{id, QJsonObject{{"zones", QJsonObject{{options.zone, zoneMap.value(options.zone)}}}}}});
                                    app.exit(0);
                                    return;
                                }
                                printShapes({{id, deviceShapes(id)}});
                                app.exit(0);
                                return;
                            }
                            QJsonObject params{{"id", id}, {"shape", options.shape}};
                            if (!options.zone.isEmpty()) {
                                params.insert("zone", options.zone);
                            }
                            client.request("layout.setShape", params,
                                [&, id](const QJsonObject &result, const QString &setErr) {
                                    if (!setErr.isEmpty()) {
                                        fail(setErr);
                                        return;
                                    }
                                    if (!options.zone.isEmpty()) {
                                        QJsonObject shape = Shape{}.toJson();
                                        for (const auto &entry : result.value("zones").toArray()) {
                                            const auto zone = entry.toObject();
                                            if (zone.value("id") == options.zone) {
                                                shape = shapeOrLine(zone);
                                                break;
                                            }
                                        }
                                        printShapes({{id, QJsonObject{{"zones", QJsonObject{{options.zone, shape}}}}}});
                                    } else {
                                        printShapes({{id, QJsonObject{{"shape", shapeOrLine(result)}}}});
                                    }
                                    app.exit(0);
                                });
                        });
                });
            return;
        }
        client.request("layout.get", {}, [&](const QJsonObject &layout, const QString &failure) {
            if (!failure.isEmpty()) {
                fail(failure);
                return;
            }
            const bool needsZones = options.layoutAction == Cli::LayoutAction::Zones
                || options.layoutAction == Cli::LayoutAction::Split
                || options.layoutAction == Cli::LayoutAction::Rejoin
                || !options.zone.isEmpty();
            if (needsZones) {
                client.request("layout.zones", {}, [&, layout](const QJsonObject &zones, const QString &zoneFailure) {
                    if (!zoneFailure.isEmpty()) {
                        fail(zoneFailure);
                        return;
                    }
                    QStringList ids = layout.keys();
                    for (const auto &key : zones.keys()) {
                        if (!ids.contains(key)) {
                            ids.append(key);
                        }
                    }
                    QString error;
                    const auto id = Cli::resolveDevice(options.device, ids, &error);
                    if (!error.isEmpty()) {
                        fail(error);
                        return;
                    }
                    if (options.layoutAction == Cli::LayoutAction::Zones) {
                        client.request("layout.zones", {{"id", id}}, [&](const QJsonObject &value, const QString &err) {
                            if (!err.isEmpty()) {
                                fail(err);
                                return;
                            }
                            printZones(value);
                            app.exit(0);
                        });
                        return;
                    }
                    if (options.layoutAction == Cli::LayoutAction::Split) {
                        client.request("layout.split", {{"id", id}}, [&, id](const QJsonObject &value, const QString &err) {
                            if (!err.isEmpty()) {
                                fail(err);
                                return;
                            }
                            printZones({{id, value}});
                            app.exit(0);
                        });
                        return;
                    }
                    if (options.layoutAction == Cli::LayoutAction::Rejoin) {
                        client.request("layout.rejoin", {{"id", id}}, [&](const QJsonObject &, const QString &err) {
                            if (!err.isEmpty()) {
                                fail(err);
                                return;
                            }
                            client.request("layout.get", {}, [&](const QJsonObject &value, const QString &getErr) {
                                if (!getErr.isEmpty()) {
                                    fail(getErr);
                                    return;
                                }
                                print(value);
                                app.exit(0);
                            });
                        });
                        return;
                    }
                    if (options.reset || options.layoutAction == Cli::LayoutAction::Rename) {
                        const QJsonObject change{{"customZoneNames", QJsonObject{{options.zone, options.zoneName}}}};
                        const QJsonObject params = options.reset
                            ? QJsonObject{{"id", id}, {"zone", options.zone}}
                            : QJsonObject{{"devices", QJsonObject{{id, change}}}};
                        client.request(options.reset ? "layout.reset" : "layout.restore", params,
                            [&, id](const QJsonObject &, const QString &err) {
                                if (!err.isEmpty()) {
                                    fail(err);
                                    return;
                                }
                                client.request("layout.zones", {{"id", id}},
                                    [&](const QJsonObject &value, const QString &getErr) {
                                        if (!getErr.isEmpty()) {
                                            fail(getErr);
                                            return;
                                        }
                                        printZones(value);
                                        app.exit(0);
                                    });
                            });
                        return;
                    }
                    client.request("layout.zones", {{"id", id}}, [&, id](const QJsonObject &deviceZones, const QString &err) {
                        if (!err.isEmpty()) {
                            fail(err);
                            return;
                        }
                        QJsonObject foundZone;
                        for (const auto &entry : deviceZones.value(id).toObject().value("zones").toArray()) {
                            if (entry.toObject().value("id") == options.zone) {
                                foundZone = entry.toObject();
                                break;
                            }
                        }
                        if (foundZone.isEmpty()) {
                            fail(QObject::tr("Unknown zone: %1").arg(options.zone));
                            return;
                        }
                        if (options.assignments.isEmpty()) {
                            auto filtered = deviceZones.value(id).toObject();
                            filtered.insert("zones", QJsonArray{foundZone});
                            printZones({{id, filtered}});
                            app.exit(0);
                            return;
                        }
                        QJsonObject placement;
                        for (const auto &field : {"x", "y", "width", "height", "rotation"}) {
                            placement.insert(field, foundZone.value(field).toDouble());
                        }
                        for (const auto &assignment : options.assignments) {
                            const auto name = assignment.section('=', 0, 0);
                            bool ok = false;
                            const double value = assignment.section('=', 1).toDouble(&ok);
                            if (!placement.contains(name) || !ok || !std::isfinite(value)) {
                                fail(QObject::tr("Invalid placement assignment: %1").arg(assignment));
                                return;
                            }
                            placement.insert(name, value);
                        }
                        client.request("layout.set", {{"id", id}, {"zone", options.zone}, {"placement", placement}},
                            [&, id](const QJsonObject &, const QString &setErr) {
                                if (!setErr.isEmpty()) {
                                    fail(setErr);
                                    return;
                                }
                                client.request("layout.zones", {{"id", id}},
                                    [&](const QJsonObject &value, const QString &getErr) {
                                        if (!getErr.isEmpty()) {
                                            fail(getErr);
                                            return;
                                        }
                                        printZones(value);
                                        app.exit(0);
                                    });
                            });
                    });
                });
                return;
            }
            QString error;
            QString id;
            if (!options.device.isEmpty()) {
                id = Cli::resolveDevice(options.device, layout.keys(), &error);
            }
            QJsonObject params;
            if (!id.isEmpty()) {
                params.insert("id", id);
            }
            if (!options.reset && !options.assignments.isEmpty() && error.isEmpty()) {
                const auto source = layout.value(id).toObject();
                QJsonObject placement;
                for (const auto &field : {"x", "y", "width", "height", "rotation"}) {
                    placement.insert(field, source.value(field).toDouble());
                }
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
                fail(error);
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
                        fail(error);
                        return;
                    }
                    client.request("layout.get", {}, [&](const QJsonObject &value, const QString &error) {
                        if (!error.isEmpty()) {
                            fail(error);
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
    case Cli::Command::Profile:
        return profileCommand(app, options);
    case Cli::Command::Identify:
        return identifyCommand(app, options);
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
                                          "theme [--json] | color [#rrggbb] [--json] | "
                                          "effects [import <file> [--as <id>] [--replace] [--trust] | "
                                          "export <id> <file> [--replace] | delete <id>] [--json] | "
                                          "profile [list | save <name> [--replace] | apply <name> | update <name> | "
                                          "rename <name> <new-name> | duplicate <name> <new-name> | delete <name>] [--json] | "
                                          "identify (<device-id> [zone-id] | --stop) [--json] | "
                                          "effect [id] [name=value ...] [--json] | "
                                          "output [--device id] [gamma=value saturation=value brightness=value "
                                          "red=value green=value blue=value] [--json] | "
                                          "layout [zones [device-id] | split <device-id> | rejoin <device-id> | "
                                          "shape [device-id] [--zone zone-id] [line | ring | frame | matrix | --clear] "
                                          "[--columns n] [--zigzag] [--reverse] | "
                                          "reset [device-id] [--zone zone-id] | "
                                          "<device-id> --zone zone-id --name <name> | "
                                          "[device-id] [--zone zone-id] [field=value ...]] [--json] | "
                                          "--help | --version]") << Qt::endl
                            << QObject::tr("Use --name \"\" to restore the plugin's zone name.") << Qt::endl;
        return 0;
    case Cli::Command::Version:
        QTextStream(stdout) << Cli::Version << Qt::endl;
        return 0;
    default:
        QTextStream(stderr) << options.error << Qt::endl;
        return 2;
    }
}
