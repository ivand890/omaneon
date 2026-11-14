#include "cli.h"
#include <QCoreApplication>
#include <QHash>
#include <QRegularExpression>
#include "parameters.h"
#include <cmath>

Cli::Options Cli::parse(const QStringList &arguments)
{
    Options result;
    if (arguments.isEmpty()) {
        return result;
    }
    const QString command = arguments.first();
    const QHash<QString, Command> commands{{"daemon", Command::Daemon}, {"status", Command::Status},
                                          {"devices", Command::Devices}, {"color", Command::Color},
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
        const bool jsonCommand = result.command == Command::Status || result.command == Command::Devices
            || result.command == Command::Color || result.command == Command::Effects
            || result.command == Command::Theme || result.command == Command::Effect || result.command == Command::Layout;
        if (jsonCommand && argument == "--json" && !result.json) {
            result.json = true;
        } else if (result.command == Command::Layout && argument == "reset"
                   && result.device.isEmpty() && !result.reset && result.assignments.isEmpty()) {
            result.reset = true;
        } else if (result.command == Command::Layout && !result.reset && !result.device.isEmpty()
                   && argument.contains('=')) {
            result.assignments.append(argument);
        } else if (result.command == Command::Layout && result.device.isEmpty()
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
    return result;
}

bool Cli::typedValues(const QStringList &assignments, const QJsonArray &specs,
                      QJsonObject *values, QString *error)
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
        if (split <= 0 || spec.isEmpty() || !Parameters::effectValue(spec.toVariantMap(), value.toVariant())) {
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
            text += '\n';
        }
    }
    return text;
}
