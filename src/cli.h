#pragma once

#include <QStringList>

namespace Cli {
enum class Command { Window, Daemon, Status, Devices, Color, Help, Version, Error };

struct Options {
    Command command = Command::Window;
    bool json = false;
    QString color;
    QString error;
};

Options parse(const QStringList &arguments);
inline constexpr const char *Version = "0.1.0";
}
