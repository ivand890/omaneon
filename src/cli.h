#pragma once

#include <QStringList>
#include <QJsonArray>
#include <QJsonObject>

namespace Cli {
enum class Command { Window, Daemon, Status, Theme, Devices, Color, Effects, Effect, Layout, Help, Version, Error };

struct Options {
    Command command = Command::Window;
    bool json = false;
    QString color;
    QString device;
    bool reset = false;
    QString effect;
    QStringList assignments;
    QString error;
};

bool typedValues(const QStringList &assignments, const QJsonArray &specs,
                 QJsonObject *values, QString *error);
QString resolveDevice(const QString &prefix, const QStringList &ids, QString *error);
QString humanEffect(const QJsonValue &value);
Options parse(const QStringList &arguments);
inline constexpr const char *Version = "0.1.0";
}
