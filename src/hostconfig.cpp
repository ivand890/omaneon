#include "hostconfig.h"
#include <QDir>
#include <QDebug>
#include <QObject>
#include <cmath>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

QString HostConfig::directory()
{
    if (qEnvironmentVariableIsSet("OMANEON_CONFIG_DIR")) {
        const QString dir = qEnvironmentVariable("OMANEON_CONFIG_DIR");
        return dir.isEmpty() ? dir : QDir::cleanPath(dir);
    }
    const QString base = qEnvironmentVariable("XDG_CONFIG_HOME");
    return QDir::cleanPath((base.isEmpty() ? QDir::homePath() + "/.config" : base) + "/omaneon");
}

bool HostConfig::smbusEnabled(const QString &directory)
{
    if (qEnvironmentVariable("OMANEON_SMBUS") == "0") {
        return false;
    }
    QFile file(directory + "/config.json");
    if (!file.open(QIODevice::ReadOnly)) {
        return true;
    }
    return QJsonDocument::fromJson(file.read(65536)).object().value("smbus") != QJsonValue(false);
}

void HostConfig::addSmbus(QList<DeviceEnumerator *> *children, const QString &directory,
                          const std::function<DeviceEnumerator *()> &factory)
{
    if (smbusEnabled(directory)) {
        children->append(factory());
    }
}

int HostConfig::framesPerSecond(const QString &directory)
{
    QFile file(directory + "/config.json");
    if (!file.open(QIODevice::ReadOnly)) {
        return 30;
    }
    const auto value = QJsonDocument::fromJson(file.read(65536)).object().value("fps");
    if (value.isUndefined()) {
        return 30;
    }
    const double fps = value.toDouble();
    if (!value.isDouble() || !std::isfinite(fps) || fps < 1 || fps > 60 || std::floor(fps) != fps) {
        qWarning().noquote() << QObject::tr("Invalid config.json setting 'fps'; using 30.");
        return 30;
    }
    return int(fps);
}
