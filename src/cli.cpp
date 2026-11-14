#include "cli.h"
#include "daemonclient.h"
#include <QCoreApplication>
#include <QHash>
#include <QRegularExpression>
#include "parameters.h"
#include "outputcorrection.h"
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
                                          {"color", Command::Color},
                                          {"layout", Command::Layout}, {"effects", Command::Effects},
                                          {"theme", Command::Theme}, {"effect", Command::Effect},
                                          {"--help", Command::Help}, {"--version", Command::Version}};
    result.command = commands.value(command, Command::Error);
    if (result.command == Command::Error) {
        result.error = QCoreApplication::translate("Cli", "Unknown subcommand or option: %1").arg(command);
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
        } else if (result.command == Command::Layout && argument == "reset"
                   && result.device.isEmpty() && !result.reset && result.assignments.isEmpty()) {
            result.reset = true;
        } else if ((result.command == Command::Layout || result.command == Command::Device)
                   && !result.reset && !result.device.isEmpty()
                   && argument.contains('=')) {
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
    client->requestValue("devices.list", {}, [id, reply](const QJsonValue &result, const QString &error) {
        if (!error.isEmpty()) {
            reply({}, error);
            return;
        }
        for (const auto &entry : result.toArray()) {
            const auto device = entry.toObject();
            if (device.value("id") == id) {
                reply(device, {});
                return;
            }
        }
        reply({}, QCoreApplication::translate("Cli", "Device went away: %1").arg(id));
    });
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
                reply(device, {});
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

QString Cli::humanDevice(const QJsonObject &device)
{
    return QCoreApplication::translate("Cli", "Name: %1\nState: %2\nError: %3\n")
        .arg(device.value("name").toString(), device.value("state").toString(),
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
