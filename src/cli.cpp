#include "cli.h"
#include "daemonclient.h"
#include <QCoreApplication>
#include <QHash>
#include <QRegularExpression>
#include "parameters.h"
#include "outputcorrection.h"
#include "shape.h"
#include <cmath>

Cli::Options Cli::parse(const QStringList &arguments)
{
    Options result;
    if (arguments.isEmpty()) {
        return result;
    }
    const QString command = arguments.first();
    const QHash<QString, Command> commands{{"output", Command::Output}, {"doctor", Command::Doctor},
                                          {"daemon", Command::Daemon}, {"status", Command::Status},
                                          {"devices", Command::Devices}, {"device", Command::Device},
                                          {"color", Command::Color}, {"profile", Command::Profile},
                                          {"identify", Command::Identify},
                                          {"layout", Command::Layout}, {"effects", Command::Effects},
                                          {"theme", Command::Theme}, {"effect", Command::Effect},
                                          {"--help", Command::Help}, {"--version", Command::Version}};
    result.command = commands.value(command, Command::Error);
    if (result.command == Command::Error) {
        result.error = QCoreApplication::translate("Cli", "Unknown subcommand or option: %1").arg(command);
        return result;
    }
    if (result.command == Command::Profile) {
        QStringList words;
        bool positional = false;
        bool replace = false;
        for (const auto &argument : arguments.mid(1)) {
            if (positional || !argument.startsWith("--")) {
                words.append(argument);
            } else if (argument == "--") {
                positional = true;
            } else if (argument == "--json" && !result.json) {
                result.json = true;
            } else if (argument == "--replace" && !replace) {
                replace = true;
            } else {
                result.command = Command::Error;
                result.error = QCoreApplication::translate("Cli", "Unexpected argument: %1").arg(argument);
                return result;
            }
        }
        result.profileAction = words.isEmpty() ? QStringLiteral("list") : words.takeFirst();
        const QHash<QString, int> arity{{"list", 0}, {"save", 1}, {"apply", 1}, {"update", 1},
                                        {"rename", 2}, {"duplicate", 2}, {"delete", 1}};
        if (words.size() != arity.value(result.profileAction, -1)
            || (replace && result.profileAction != "save")) {
            result.command = Command::Error;
            result.error = QCoreApplication::translate("Cli", "Invalid profile command. See omaneon --help.");
            return result;
        }
        if (!words.isEmpty()) {
            result.profileParams.insert("name", words.first());
        }
        if (words.size() == 2) {
            result.profileParams.insert("newName", words.last());
        }
        if (replace) {
            result.profileParams.insert("replace", true);
        }
        return result;
    }
    if (result.command == Command::Identify) {
        QStringList words;
        for (const auto &argument : arguments.mid(1)) {
            if (argument == "--json" && !result.json) {
                result.json = true;
            } else if (argument == "--stop" && !result.stop) {
                result.stop = true;
            } else if (!argument.isEmpty() && !argument.startsWith('-') && words.size() < 2) {
                words.append(argument);
            } else {
                result.command = Command::Error;
                result.error = QCoreApplication::translate("Cli", "Unexpected argument: %1").arg(argument);
                return result;
            }
        }
        if (result.stop && !words.isEmpty()) {
            result.command = Command::Error;
            result.error = QCoreApplication::translate("Cli", "Cannot combine --stop with a device or zone.");
            return result;
        }
        if (!result.stop && words.isEmpty()) {
            result.command = Command::Error;
            result.error = QCoreApplication::translate("Cli", "Expected device id or --stop.");
            return result;
        }
        if (!words.isEmpty()) {
            result.device = words.first();
        }
        if (words.size() == 2) {
            result.zone = words.last();
        }
        return result;
    }
    if (result.command == Command::Effects) {
        QStringList words;
        bool positional = false;
        bool usedSeparator = false;
        bool hasAs = false;
        for (int i = 1; i < arguments.size(); ++i) {
            const auto &argument = arguments[i];
            if (positional || !argument.startsWith('-')) {
                words.append(argument);
            } else if (argument == "--") {
                positional = true;
                usedSeparator = true;
            } else if (argument == "--json" && !result.json) {
                result.json = true;
            } else if (argument == "--replace" && !result.replace) {
                result.replace = true;
            } else if (argument == "--trust" && !result.trust) {
                result.trust = true;
            } else if (argument == "--as" && !hasAs && i + 1 < arguments.size()) {
                hasAs = true;
                result.effectAs = arguments[++i];
            } else {
                result.command = Command::Error;
                result.error = QCoreApplication::translate("Cli", "Unexpected argument: %1").arg(argument);
                return result;
            }
        }
        if (words.isEmpty()) {
            if (result.replace || result.trust || hasAs || usedSeparator) {
                result.command = Command::Error;
                result.error = QCoreApplication::translate("Cli", "Invalid effects command. See omaneon --help.");
                return result;
            }
            result.effectsAction = EffectsAction::List;
            return result;
        }
        const QString action = words.takeFirst();
        if (action == "import") {
            if (words.size() != 1) {
                result.command = Command::Error;
                result.error = QCoreApplication::translate("Cli", "Invalid effects command. See omaneon --help.");
                return result;
            }
            if (hasAs && result.effectAs.isEmpty()) {
                result.command = Command::Error;
                result.error = QCoreApplication::translate("Cli", "Expected effect id after --as.");
                return result;
            }
            result.effectsAction = EffectsAction::Import;
            result.effectFile = words.first();
            return result;
        }
        if (action == "export") {
            if (words.size() != 2 || result.trust || hasAs) {
                result.command = Command::Error;
                result.error = QCoreApplication::translate("Cli", "Invalid effects command. See omaneon --help.");
                return result;
            }
            result.effectsAction = EffectsAction::Export;
            result.effect = words.first();
            result.effectFile = words.last();
            return result;
        }
        if (action == "delete") {
            if (words.size() != 1 || result.replace || result.trust || hasAs) {
                result.command = Command::Error;
                result.error = QCoreApplication::translate("Cli", "Invalid effects command. See omaneon --help.");
                return result;
            }
            result.effectsAction = EffectsAction::Delete;
            result.effect = words.first();
            return result;
        }
        result.command = Command::Error;
        result.error = QCoreApplication::translate("Cli", "Unexpected argument: %1").arg(action);
        return result;
    }
    for (int i = 1; i < arguments.size(); ++i) {
        const auto &argument = arguments[i];
        const bool jsonCommand = result.command == Command::Doctor || result.command == Command::Status
            || result.command == Command::Devices
            || result.command == Command::Device || result.command == Command::Color
            || result.command == Command::Effects
            || result.command == Command::Theme || result.command == Command::Effect
            || result.command == Command::Layout || result.command == Command::Output;
        if (jsonCommand && argument == "--json" && !result.json) {
            result.json = true;
        } else if (result.command == Command::Output && argument == "--device"
                   && result.device.isEmpty() && i + 1 < arguments.size()
                   && !arguments[i + 1].startsWith('-') && !arguments[i + 1].contains('=')) {
            result.device = arguments[++i];
        } else if (result.command == Command::Output && argument.contains('=')) {
            result.assignments.append(argument);
        } else if (result.command == Command::Layout && argument == "--zone"
                   && result.zone.isEmpty() && i + 1 < arguments.size()
                   && !arguments[i + 1].isEmpty()
                   && !arguments[i + 1].startsWith('-') && !arguments[i + 1].contains('=')
                   && (result.layoutAction == LayoutAction::Default
                       || result.layoutAction == LayoutAction::Reset)) {
            result.zone = arguments[++i];
        } else if (result.command == Command::Layout && argument == "--name"
                   && result.layoutAction == LayoutAction::Default && !result.zone.isEmpty()
                   && !result.device.isEmpty() && result.assignments.isEmpty()
                   && i + 1 < arguments.size() && !arguments[i + 1].startsWith("--")) {
            result.layoutAction = LayoutAction::Rename;
            result.zoneName = arguments[++i];
        } else if (result.command == Command::Layout
                   && argument == "shape"
                   && result.layoutAction == LayoutAction::Default
                   && result.device.isEmpty() && result.zone.isEmpty()
                   && result.assignments.isEmpty()) {
            result.layoutAction = LayoutAction::Shape;
            QStringList positionals;
            bool clear = false;
            bool hasColumns = false;
            int columns = 0;
            bool zigzag = false;
            bool reverse = false;
            for (int j = i + 1; j < arguments.size(); ++j) {
                const auto &arg = arguments[j];
                if (arg == "--json" && !result.json) {
                    result.json = true;
                } else if (arg == "--zone" && result.zone.isEmpty() && j + 1 < arguments.size()
                           && !arguments[j + 1].isEmpty()
                           && !arguments[j + 1].startsWith('-')
                           && !arguments[j + 1].contains('=')) {
                    result.zone = arguments[++j];
                } else if (arg == "--clear" && !clear) {
                    clear = true;
                } else if (arg == "--zigzag" && !zigzag) {
                    zigzag = true;
                } else if (arg == "--reverse" && !reverse) {
                    reverse = true;
                } else if (arg == "--columns" && !hasColumns && j + 1 < arguments.size()) {
                    bool ok = false;
                    const int n = arguments[++j].toInt(&ok);
                    if (!ok || n < 1 || n > Shape::MaxColumns) {
                        result.command = Command::Error;
                        result.error = QCoreApplication::translate(
                            "Cli", "Columns must be an integer from 1 to %1.")
                            .arg(Shape::MaxColumns);
                        return result;
                    }
                    hasColumns = true;
                    columns = n;
                } else if (!arg.startsWith('-') && !arg.contains('=') && positionals.size() < 2) {
                    positionals.append(arg);
                } else {
                    result.command = Command::Error;
                    result.error = QCoreApplication::translate("Cli", "Unexpected argument: %1").arg(arg);
                    return result;
                }
            }
            if (!positionals.isEmpty()) {
                result.device = positionals.first();
            }
            const QString shapeType = positionals.size() >= 2 ? positionals[1] : QString();
            if (result.device.isEmpty() && (!result.zone.isEmpty() || clear || hasColumns || zigzag || reverse)) {
                result.command = Command::Error;
                result.error = QCoreApplication::translate("Cli", "Expected device id.");
                return result;
            }
            if (clear) {
                if (!shapeType.isEmpty() || hasColumns || zigzag || reverse) {
                    result.command = Command::Error;
                    result.error = QCoreApplication::translate(
                        "Cli", "Cannot combine --clear with a shape or shape options.");
                    return result;
                }
                result.shapeSet = true;
                result.shape = Shape{}.toJson();
                return result;
            }
            if (shapeType.isEmpty()) {
                if (hasColumns || zigzag || reverse) {
                    result.command = Command::Error;
                    result.error = QCoreApplication::translate(
                        "Cli", "Specify a shape when using shape options.");
                    return result;
                }
                return result;
            }
            result.shapeSet = true;
            if (shapeType == "line") {
                if (hasColumns || zigzag || reverse) {
                    result.command = Command::Error;
                    result.error = QCoreApplication::translate(
                        "Cli", "Line shape does not accept options.");
                    return result;
                }
                result.shape = Shape{}.toJson();
            } else if (shapeType == "ring" || shapeType == "frame") {
                if (hasColumns) {
                    result.command = Command::Error;
                    result.error = QCoreApplication::translate(
                        "Cli", "--columns is only valid with matrix.");
                    return result;
                }
                if (zigzag) {
                    result.command = Command::Error;
                    result.error = QCoreApplication::translate(
                        "Cli", "--zigzag is only valid with matrix.");
                    return result;
                }
                Shape parsed;
                parsed.kind = shapeType == "ring" ? Shape::Kind::Ring : Shape::Kind::Frame;
                parsed.reverse = reverse;
                result.shape = parsed.toJson();
            } else if (shapeType == "matrix") {
                if (!hasColumns) {
                    result.command = Command::Error;
                    result.error = QCoreApplication::translate(
                        "Cli", "Matrix shape requires --columns.");
                    return result;
                }
                Shape parsed;
                parsed.kind = Shape::Kind::Matrix;
                parsed.columns = columns;
                parsed.zigzag = zigzag;
                parsed.reverse = reverse;
                result.shape = parsed.toJson();
            } else {
                result.command = Command::Error;
                result.error = QCoreApplication::translate(
                    "Cli", "Unknown shape: %1. Use line, ring, frame or matrix.").arg(shapeType);
            }
            return result;
        } else if (result.command == Command::Layout
                   && (argument == "reset" || argument == "zones"
                       || argument == "split" || argument == "rejoin")
                   && result.layoutAction == LayoutAction::Default
                   && result.device.isEmpty() && result.zone.isEmpty()
                   && result.assignments.isEmpty()) {
            if (argument == "reset") {
                result.layoutAction = LayoutAction::Reset;
                result.reset = true;
            } else if (argument == "zones") {
                result.layoutAction = LayoutAction::Zones;
            } else if (argument == "split") {
                result.layoutAction = LayoutAction::Split;
            } else {
                result.layoutAction = LayoutAction::Rejoin;
            }
        } else if (result.command == Command::Layout
                   && result.layoutAction == LayoutAction::Default
                   && !result.device.isEmpty() && argument.contains('=')) {
            result.assignments.append(argument);
        } else if (result.command == Command::Device
                   && !result.device.isEmpty() && argument.contains('=')) {
            result.assignments.append(argument);
        } else if ((result.command == Command::Layout || result.command == Command::Device)
                   && result.device.isEmpty()
                   && !argument.startsWith('-') && !argument.contains('=')) {
            result.device = argument;
        } else if (result.command == Command::Color && result.color.isEmpty()
                   && QRegularExpression("^#[0-9a-fA-F]{6}$").match(argument).hasMatch()) {
            result.color = argument;
        } else if (result.command == Command::Effect && argument.contains('=')
                   && argument.indexOf('=') > 0) {
            result.assignments.append(argument);
        } else if (result.command == Command::Effect && result.effect.isEmpty()
                   && result.assignments.isEmpty() && !argument.startsWith('-')) {
            result.effect = argument;
        } else {
            result.command = Command::Error;
            result.error = QCoreApplication::translate("Cli", "Unexpected argument: %1").arg(argument);
            break;
        }
    }
    if (result.command == Command::Device && result.device.isEmpty()) {
        result.command = Command::Error;
        result.error = QCoreApplication::translate("Cli", "Expected device id.");
    }
    if (result.command == Command::Layout
        && (result.layoutAction == LayoutAction::Split
            || result.layoutAction == LayoutAction::Rejoin
            || !result.zone.isEmpty())
        && result.device.isEmpty()) {
        result.command = Command::Error;
        result.error = QCoreApplication::translate("Cli", "Expected device id.");
    }
    if (result.command == Command::Output) {
        QJsonObject values;
        if (!outputValues(result, &values, &result.error)) {
            result.command = Command::Error;
        }
    }
    return result;
}

bool Cli::outputValues(const Options &options, QJsonObject *values, QString *error)
{
    for (const auto &assignment : options.assignments) {
        const auto key = assignment.section('=', 0, 0);
        const auto text = assignment.section('=', 1);
        const bool inherit = text == "inherit" && !options.device.isEmpty();
        bool ok = false;
        const double number = text.toDouble(&ok);
        if (!OutputCorrection::defaults().contains(key)
            || (!inherit && (!ok || !OutputCorrection::valid(key, number)))) {
            *error = QCoreApplication::translate("Cli", "Invalid output parameter: %1").arg(key);
            return false;
        }
        values->insert(key, inherit ? QJsonValue(QJsonValue::Null) : QJsonValue(number));
    }
    return true;
}

bool Cli::typedValues(const QStringList &assignments, const QJsonArray &specs,
                      QJsonObject *values, QString *error, bool effect)
{
    QJsonObject parsed;
    for (const auto &assignment : assignments) {
        const auto split = assignment.indexOf('=');
        const auto name = assignment.left(split);
        const auto text = assignment.mid(split + 1);
        QJsonObject spec;
        for (const auto &item : specs) {
            if (item.toObject().value("property") == name) {
                spec = item.toObject();
                break;
            }
        }
        QJsonValue value(text);
        const auto type = spec.value("type").toString();
        if (type == "number") {
            bool ok = false;
            const double number = text.toDouble(&ok);
            value = ok && std::isfinite(number) ? QJsonValue(number) : QJsonValue();
        } else if (type == "boolean") {
            value = text == "true" ? QJsonValue(true)
                : text == "false" ? QJsonValue(false) : QJsonValue();
        }
        const bool valid = effect ? Parameters::effectValue(spec.toVariantMap(), value.toVariant())
                                  : Parameters::value(spec.toVariantMap(), value.toVariant());
        if (split <= 0 || spec.isEmpty() || !valid) {
            *error = QCoreApplication::translate("Cli", "Invalid value for parameter: %1").arg(name);
            return false;
        }
        parsed.insert(name, value);
    }
    *values = parsed;
    return true;
}

QString Cli::resolveDevice(const QString &prefix, const QStringList &ids, QString *error)
{
    if (ids.contains(prefix)) {
        return prefix;
    }
    QStringList matches;
    for (const auto &id : ids) {
        if (id.startsWith(prefix)) {
            matches.append(id);
        }
    }
    if (matches.size() != 1) {
        *error = QCoreApplication::translate("Cli", "Device prefix is unknown or ambiguous: %1").arg(prefix);
        return {};
    }
    return matches.first();
}

QString Cli::humanEffect(const QJsonValue &value)
{
    QString text;
    if (value.isArray()) {
        text = QCoreApplication::translate("Cli", "ID\tNAME\tPARAMETERS\tERROR") + '\n';
        for (const auto &entry : value.toArray()) {
            const auto e = entry.toObject();
            text += e.value("id").toString() + '\t' + e.value("name").toString() + '\t'
                + QString::number(e.value("parameters").toArray().size()) + '\t'
                + e.value("error").toString() + '\n';
        }
    } else {
        const auto e = value.toObject();
        text = e.value("id").toString() + '\n';
        for (const auto &entry : e.value("parameters").toArray()) {
            const auto p = entry.toObject();
            const auto v = p.value("value").toVariant().toString();
            text += p.value("property").toString() + " = " + v;
            if (p.contains("min") || p.contains("max")) {
                text += " [" + p.value("min").toVariant().toString() + ", "
                    + p.value("max").toVariant().toString() + "]";
            } else if (p.contains("values")) {
                QStringList values;
                for (const auto &choice : p.value("values").toArray()) {
                    values.append(choice.toString());
                }
                text += " [" + values.join(", ") + "]";
            }
            if (p.contains("step")) {
                text += QCoreApplication::translate("Cli", " (step %1)")
                    .arg(p.value("step").toVariant().toString());
            }
            text += '\n';
        }
    }
    return text;
}

namespace {
using DeviceReply = std::function<void(const QJsonObject &, const QString &)>;

void deviceResult(DaemonClient *client, const QString &id, const DeviceReply &reply)
{
    client->request("devices.get", {{"id", id}}, reply);
}

void setDeviceValues(DaemonClient *client, const QString &id, QJsonObject values, const DeviceReply &reply)
{
    if (values.isEmpty()) {
        deviceResult(client, id, reply);
        return;
    }
    const auto property = values.begin().key();
    const auto value = values.take(property);
    client->request("devices.setProperty", {{"id", id}, {"property", property}, {"value", value}},
        [client, id, values, reply](const QJsonObject &, const QString &error) {
            if (!error.isEmpty()) {
                reply({}, error);
                return;
            }
            setDeviceValues(client, id, values, reply);
        });
}
}

void Cli::requestDevice(DaemonClient *client, const Options &options, DeviceReply reply)
{
    client->requestValue("devices.list", {}, [client, options, reply](const QJsonValue &result,
                                                                    const QString &failure) {
        if (!failure.isEmpty()) {
            reply({}, failure);
            return;
        }
        QStringList ids;
        for (const auto &entry : result.toArray()) {
            ids.append(entry.toObject().value("id").toString());
        }
        QString error;
        const auto id = resolveDevice(options.device, ids, &error);
        if (!error.isEmpty()) {
            reply({}, error);
            return;
        }
        for (const auto &entry : result.toArray()) {
            const auto device = entry.toObject();
            if (device.value("id") != id) {
                continue;
            }
            if (options.assignments.isEmpty()) {
                deviceResult(client, id, reply);
                return;
            }
            QJsonObject values;
            // Validate the whole command before sending any updates to the worker.
            if (!typedValues(options.assignments, device.value("parameters").toArray(),
                             &values, &error, false)) {
                reply({}, error);
                return;
            }
            setDeviceValues(client, id, values, reply);
            return;
        }
    });
}

QString Cli::deviceStateLabel(const QString &state)
{
    if (state == "running") {
        return QCoreApplication::translate("Cli", "running");
    }
    if (state == "starting") {
        return QCoreApplication::translate("Cli", "starting");
    }
    if (state == "failed") {
        return QCoreApplication::translate("Cli", "failed");
    }
    if (state == "absent") {
        return QCoreApplication::translate("Cli", "device off (receiver connected)");
    }
    return state;
}

QString Cli::humanStatus(const QJsonObject &status)
{
    QString text;
    text += QCoreApplication::translate("Cli", "Daemon is running. Version: %1, PID: %2, uptime: %3 seconds")
        .arg(status.value("version").toString()).arg(status.value("pid").toInteger())
        .arg(status.value("uptimeSeconds").toInteger()) + '\n';
    for (const auto &value : status.value("conflicts").toArray()) {
        const auto conflict = value.toObject();
        text += QCoreApplication::translate("Cli", "Warning: %1 (PID %2) may conflict with lighting.")
            .arg(conflict.value("name").toString()).arg(conflict.value("pid").toInteger()) + '\n';
    }
    const auto states = status.value("deviceStates").toObject();
    // Keep known states in a predictable display order before any unknown state keys.
    QStringList stateOrder{"running", "starting", "absent", "failed"};
    for (auto it = states.begin(); it != states.end(); ++it) {
        if (!stateOrder.contains(it.key())) {
            stateOrder.append(it.key());
        }
    }
    QStringList deviceParts;
    for (const auto &state : stateOrder) {
        const int count = states.value(state).toInt();
        if (count > 0) {
            deviceParts.append(QCoreApplication::translate("Cli", "%1 %2")
                .arg(count).arg(deviceStateLabel(state)));
        }
    }
    if (deviceParts.isEmpty()) {
        const int count = status.value("devices").toInt();
        text += (count > 0 ? QCoreApplication::translate("Cli", "Devices: %1").arg(count)
                           : QCoreApplication::translate("Cli", "Devices: none")) + '\n';
    } else {
        text += QCoreApplication::translate("Cli", "Devices: %1")
            .arg(deviceParts.join(QCoreApplication::translate("Cli", ", "))) + '\n';
    }
    if (status.value("idle").toBool()) {
        text += QCoreApplication::translate("Cli", "Frame rate: idle on a static effect") + '\n';
    } else {
        text += QCoreApplication::translate("Cli", "Frame rate: target %1 fps, measured %2 fps")
            .arg(status.value("fps").toInt())
            .arg(status.value("measuredFps").toDouble(), 0, 'f', 1) + '\n';
    }
    text += QCoreApplication::translate("Cli", "Render: %1 ms")
        .arg(status.value("renderMs").toDouble(), 0, 'f', 2) + '\n';
    text += QCoreApplication::translate("Cli", "Theme: %1").arg(status.value("theme").toString()) + '\n';
    text += QCoreApplication::translate("Cli", "Effect: %1, render backend: %2")
        .arg(status.value("effect").toString(), status.value("renderBackend").toString()) + '\n';
    const auto audio = status.value("audio").toObject();
    const auto audioState = audio.value("state").toString();
    const QHash<QString, QString> audioLabels{
        {"inactive", QCoreApplication::translate("Cli", "inactive")},
        {"connecting", QCoreApplication::translate("Cli", "connecting")},
        {"capturing", QCoreApplication::translate("Cli", "capturing")},
        {"silent", QCoreApplication::translate("Cli", "silent")},
        {"no-sink", QCoreApplication::translate("Cli", "no sink")},
        {"unavailable", QCoreApplication::translate("Cli", "unavailable")}};
    text += QCoreApplication::translate("Cli", "Audio: %1").arg(audioLabels.value(audioState, audioState));
    if (!audio.value("error").toString().isEmpty()) {
        text += QCoreApplication::translate("Cli", " (%1)").arg(audio.value("error").toString());
    }
    text += '\n';
    const auto screen = status.value("screen").toObject();
    const auto screenState = screen.value("state").toString();
    const QHash<QString, QString> screenLabels{
        {"inactive", QCoreApplication::translate("Cli", "inactive")},
        {"requesting", QCoreApplication::translate("Cli", "requesting")},
        {"capturing", QCoreApplication::translate("Cli", "capturing")},
        {"denied", QCoreApplication::translate("Cli", "denied")},
        {"unavailable", QCoreApplication::translate("Cli", "unavailable")}};
    text += QCoreApplication::translate("Cli", "Screen: %1").arg(screenLabels.value(screenState, screenState));
    const auto screenError = screen.value("error").toString();
    if (!screenError.isEmpty()) {
        text += QCoreApplication::translate("Cli", " (%1)").arg(screenError);
    }
    text += '\n';
    const auto identify = status.value("identify").toObject();
    if (identify.value("active").toBool()) {
        QStringList targets;
        for (const auto &entry : identify.value("targets").toArray()) {
            const auto obj = entry.toObject();
            const auto id = obj.value("id").toString();
            const auto zone = obj.value("zone").toString();
            targets.append(zone.isEmpty() ? id
                : QCoreApplication::translate("Cli", "%1 (%2)").arg(id, zone));
        }
        text += QCoreApplication::translate("Cli", "Identifying: %1")
            .arg(targets.join(QCoreApplication::translate("Cli", ", "))) + '\n';
    }
    return text;
}

QString Cli::humanDevices(const QJsonArray &devices)
{
    QString text = QCoreApplication::translate("Cli", "ID\tNAME\tSTATE\tLEDS\tERROR") + '\n';
    for (const auto &item : devices) {
        const auto device = item.toObject();
        text += device.value("id").toString() + '\t' + device.value("name").toString() + '\t'
            + deviceStateLabel(device.value("state").toString()) + '\t'
            + QString::number(device.value("ledCount").toInt()) + '\t'
            + device.value("error").toString() + '\n';
    }
    return text;
}

QString Cli::humanDevice(const QJsonObject &device)
{
    return QCoreApplication::translate("Cli", "Name: %1\nState: %2\nError: %3\n")
        .arg(device.value("name").toString(), deviceStateLabel(device.value("state").toString()),
             device.value("error").toString()) + humanEffect(device);
}

QString Cli::humanOutput(const QJsonObject &output)
{
    const QStringList keys{"brightness", "gamma", "saturation", "red", "green", "blue"};
    QString text = QCoreApplication::translate("Cli", "DEVICE\tBRIGHTNESS\tGAMMA\tSATURATION\tRED\tGREEN\tBLUE")
        + '\n';
    const auto row = [&](const QString &name, const QJsonObject &values) {
        QString result = name;
        for (const auto &key : keys) {
            result += '\t';
            result += values.contains(key) ? QString::number(values.value(key).toDouble(), 'f', 2) : "-";
        }
        return result + '\n';
    };
    text += row(QCoreApplication::translate("Cli", "Global"), output);
    const auto devices = output.value("devices").toObject();
    for (auto it = devices.begin(); it != devices.end(); ++it) {
        if (!it.value().toObject().isEmpty()) {
            text += row(it.key(), it.value().toObject());
        }
    }
    return text;
}

QString Cli::humanLayoutZones(const QJsonObject &zones)
{
    QString text = QCoreApplication::translate(
        "Cli", "DEVICE\tZONE\tNAME\tSPLIT\tLEDS\tX\tY\tWIDTH\tHEIGHT\tROTATION") + '\n';
    for (auto it = zones.begin(); it != zones.end(); ++it) {
        const auto device = it.value().toObject();
        const QString split = device.value("split").toBool()
            ? QCoreApplication::translate("Cli", "yes")
            : QCoreApplication::translate("Cli", "no");
        for (const auto &entry : device.value("zones").toArray()) {
            const auto zone = entry.toObject();
            text += it.key() + '\t' + zone.value("id").toString() + '\t'
                + zone.value("customName").toString(zone.value("name").toString()) + '\t' + split + '\t'
                + QString::number(zone.value("ledCount").toInt());
            for (const auto &field : {"x", "y", "width", "height", "rotation"}) {
                text += '\t' + QString::number(zone.value(field).toDouble());
            }
            text += '\n';
        }
    }
    return text;
}

QString Cli::humanLayoutShapes(const QJsonObject &shapes)
{
    QString text = QCoreApplication::translate("Cli", "DEVICE\tZONE\tSHAPE") + '\n';
    const auto formatShape = [](const QJsonValue &value) {
        Shape parsed;
        if (Shape::fromJson(value, &parsed)) {
            return Shape::describe(parsed);
        }
        return Shape::kindName(Shape::Kind::Line);
    };
    for (auto it = shapes.begin(); it != shapes.end(); ++it) {
        const auto entry = it.value().toObject();
        if (entry.contains("zones")) {
            const auto zones = entry.value("zones").toObject();
            for (auto z = zones.begin(); z != zones.end(); ++z) {
                text += it.key() + '\t' + z.key() + '\t' + formatShape(z.value()) + '\n';
            }
        } else {
            text += it.key() + "\t-\t" + formatShape(entry.value("shape")) + '\n';
        }
    }
    return text;
}

QString Cli::humanIdentify(const QJsonObject &result)
{
    if (!result.value("active").toBool()) {
        return QCoreApplication::translate("Cli", "Stopped identifying.") + '\n';
    }
    const auto formatTarget = [](const QJsonObject &target) {
        const auto id = target.value("id").toString();
        const auto zone = target.value("zone").toString();
        return zone.isEmpty() ? id
            : QCoreApplication::translate("Cli", "%1 (%2)").arg(id, zone);
    };
    QStringList blinking;
    for (const auto &entry : result.value("targets").toArray()) {
        blinking.append(formatTarget(entry.toObject()));
    }
    QString text = QCoreApplication::translate("Cli", "Identifying: %1")
        .arg(blinking.join(QCoreApplication::translate("Cli", ", "))) + '\n';
    const auto skipped = result.value("skipped").toArray();
    if (!skipped.isEmpty()) {
        QStringList items;
        for (const auto &entry : skipped) {
            const auto obj = entry.toObject();
            items.append(QCoreApplication::translate("Cli", "%1 (%2)")
                .arg(formatTarget(obj), deviceStateLabel(obj.value("state").toString())));
        }
        text += QCoreApplication::translate("Cli", "Skipped: %1")
            .arg(items.join(QCoreApplication::translate("Cli", ", "))) + '\n';
    }
    return text;
}
