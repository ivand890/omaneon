#pragma once

#include <QString>
#include <QList>
#include <functional>

class DeviceEnumerator;

// Factory injection lets tests prove disabling SMBus never constructs an enumerator.
class HostConfig
{
public:
    static bool smbusEnabled(const QString &directory);
    static QString directory();
    static int framesPerSecond(const QString &directory);
    static void addSmbus(QList<DeviceEnumerator *> *children, const QString &directory,
                         const std::function<DeviceEnumerator *()> &factory);
};
