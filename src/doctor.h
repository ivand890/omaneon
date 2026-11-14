#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

struct DoctorPaths
{
    QString sys = "/sys";
    QString dev = "/dev";
    QString proc = "/proc";
    QString config;
    QStringList plugins;
    QStringList effects;
    bool graphical = false;
};

namespace Doctor {
QJsonArray check(const DoctorPaths &paths, const QJsonObject &status = {});
int exitCode(const QJsonArray &checks);
int run(bool json);
}
