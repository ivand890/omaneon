#include "cli.h"
#include <QCoreApplication>
Cli::Options Cli::parse(const QStringList &arguments) {
    Options result;
    if (arguments.isEmpty()) return result;
    const QString command = arguments.first();
    if (command == "daemon") result.command = Command::Daemon;
    else if (command == "status") result.command = Command::Status;
    else if (command == "--help") result.command = Command::Help;
    else if (command == "--version") result.command = Command::Version;
    else { result.command = Command::Error; result.error = QCoreApplication::translate("Cli", "Unknown subcommand or option: %1").arg(command); return result; }
    for (int i = 1; i < arguments.size(); ++i) {
        if (result.command == Command::Status && arguments[i] == "--json" && !result.json) result.json = true;
        else { result.command = Command::Error; result.error = QCoreApplication::translate("Cli", "Unexpected argument: %1").arg(arguments[i]); break; }
    }
    return result;
}
