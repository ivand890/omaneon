#pragma once

#include <QStringList>
#include <QJsonArray>
#include <QJsonObject>
#include <functional>

class DaemonClient;

namespace Cli {
enum class Command {
    Output, Window, Doctor, Daemon, Status, Theme, Devices, Device, Color, Effects, Effect, Layout, Help, Version, Error
};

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

bool outputValues(const Options &options, QJsonObject *values, QString *error);
bool typedValues(const QStringList &assignments, const QJsonArray &specs,
                 QJsonObject *values, QString *error, bool effect = true);
QString resolveDevice(const QString &prefix, const QStringList &ids, QString *error);
void requestDevice(DaemonClient *client, const Options &options,
                   std::function<void(const QJsonObject &, const QString &)> reply);
QString deviceStateLabel(const QString &state);
QString humanStatus(const QJsonObject &status);
QString humanDevices(const QJsonArray &devices);
QString humanOutput(const QJsonObject &output);
QString humanDevice(const QJsonObject &device);
QString humanEffect(const QJsonValue &value);
Options parse(const QStringList &arguments);
inline constexpr const char *Version = "0.1.0";
}
