#pragma once

#include <QStringList>
#include <QJsonArray>
#include <QJsonObject>

namespace Cli {
enum class Command { Window, Daemon, Status, Devices, Color, Effects, Effect, Help, Version, Error };

struct Options {
    Command command = Command::Window;
    bool json = false;
    QString color;
    QString effect;
    QStringList assignments;
    QString error;
};

bool typedValues(const QStringList &assignments, const QJsonArray &specs,
                 QJsonObject *values, QString *error);
Options parse(const QStringList &arguments);
inline constexpr const char *Version = "0.1.0";
}
