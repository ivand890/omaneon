#include "cli.h"
#include <QCoreApplication>
#include <QHash>
#include <QRegularExpression>

Cli::Options Cli::parse(const QStringList &arguments)
{
    Options result;
    if (arguments.isEmpty()) {
        return result;
    }
    const QString command = arguments.first();
    const QHash<QString, Command> commands{{"daemon", Command::Daemon}, {"status", Command::Status},
                                          {"devices", Command::Devices}, {"color", Command::Color},
                                          {"--help", Command::Help}, {"--version", Command::Version}};
    result.command = commands.value(command, Command::Error);
    if (result.command == Command::Error) {
        result.error = QCoreApplication::translate("Cli", "Unknown subcommand or option: %1").arg(command);
        return result;
    }
    for (int i = 1; i < arguments.size(); ++i) {
        const auto &argument = arguments[i];
        const bool jsonCommand = result.command == Command::Status || result.command == Command::Devices
            || result.command == Command::Color;
        if (jsonCommand && argument == "--json" && !result.json) {
            result.json = true;
        } else if (result.command == Command::Color && result.color.isEmpty()
                   && QRegularExpression("^#[0-9a-fA-F]{6}$").match(argument).hasMatch()) {
            result.color = argument;
        } else {
            result.command = Command::Error;
            result.error = QCoreApplication::translate("Cli", "Unexpected argument: %1").arg(argument);
            break;
        }
    }
    return result;
}
