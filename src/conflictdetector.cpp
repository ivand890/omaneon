#include "conflictdetector.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>

ConflictDetector::ConflictDetector(const QString &procRoot, QObject *parent)
    : QObject(parent), m_root(procRoot)
{
    refresh();
    connect(&m_timer, &QTimer::timeout, this, &ConflictDetector::refresh);
    m_timer.start(30000);
}

QJsonArray ConflictDetector::scan(const QString &procRoot)
{
    // Canonical, case-insensitive executable basenames. No process is modified.
    const QStringList known{"openrgb", "hypercolor", "hypercolord", "signalrgb"};
    QJsonArray result;
    for (const auto &pid : QDir(procRoot).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        bool valid = false;
        const auto number = pid.toLongLong(&valid);
        if (!valid || number <= 0) {
            continue;
        }
        const QString base = procRoot + '/' + pid + '/';
        QFile comm(base + "comm");
        QStringList names;
        if (comm.open(QIODevice::ReadOnly)) {
            names.append(QString::fromLocal8Bit(comm.readAll()).trimmed());
        }
        names.append(QFileInfo(QFileInfo(base + "exe").symLinkTarget()).fileName());
        for (const auto &name : names) {
            if (known.contains(name.toLower())) {
                result.append(QJsonObject{{"name", name}, {"pid", number}});
                break;
            }
        }
    }
    return result;
}

void ConflictDetector::refresh()
{
    m_conflicts = scan(m_root);
}
