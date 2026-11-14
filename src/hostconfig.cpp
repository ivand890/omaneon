#include "hostconfig.h"
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

QString HostConfig::directory()
{
    if (qEnvironmentVariableIsSet("OMANEON_CONFIG_DIR")) {
        return qEnvironmentVariable("OMANEON_CONFIG_DIR");
    }
    const QString base = qEnvironmentVariable("XDG_CONFIG_HOME");
    return (base.isEmpty() ? QDir::homePath() + "/.config" : base) + "/omaneon";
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
