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
                                          {"effects", Command::Effects}, {"effect", Command::Effect},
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
            || result.command == Command::Effect;
        if (jsonCommand && argument == "--json" && !result.json) {
            result.json = true;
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
        if (split <= 0 || spec.isEmpty() || !Parameters::value(spec.toVariantMap(), value.toVariant())) {
            *error = QCoreApplication::translate("Cli", "Invalid value for parameter: %1").arg(name);
            return false;
        }
        parsed.insert(name, value);
    }
    *values = parsed;
    return true;
}
