#include "settings.h"
#include "layout.h"
#include "hostconfig.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QUuid>
#include <unistd.h>
#include <QDebug>

Settings::Settings(QObject *parent, const QString &fileName) : QObject(parent)
{
    m_path = HostConfig::directory() + '/' + fileName;
    m_timer.setSingleShot(true);
    m_timer.setInterval(500);
    connect(&m_timer, &QTimer::timeout, this, &Settings::flush);
    QFile file(m_path);
    if (!file.exists()) {
        return;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        warn(tr("Cannot read saved state."));
        return;
    }
    const auto document = QJsonDocument::fromJson(file.readAll());
    file.close();
    const auto state = document.object();
    Layout layout;
    QString error;
    const bool valid = fileName == "layout.json"
        ? state.value("placements").isObject()
            && Layout::fromJson(state.value("placements").toObject(), &layout, &error)
        : state.value("effects").isObject() && state.value("devices").isObject()
            && state.value("activeEffect").isString();
    if (!document.isObject() || state.value("version") != 1 || !valid) {
        warn(tr("Invalid saved state; using defaults."));
        QFile::remove(m_path + ".bad");
        file.rename(m_path + ".bad");
        return;
    }
    m_state = state;
}

Settings::~Settings()
{
    flush();
}

void Settings::warn(const QString &message)
{
    if (!m_warned) {
        qWarning().noquote() << message;
        m_warned = true;
    }
}

void Settings::backup()
{
    backupFile(m_path);
}

bool Settings::backupFile(const QString &path)
{
    const auto contents = [](const QString &name) {
        QFile file(name);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    };
    QString target = path + ".bad";
    for (int i = 1; QFileInfo::exists(target) || QFileInfo(target).isSymLink(); ++i) {
        // A skipped file stays in place, so every start would otherwise add another copy.
        if (contents(target) == contents(path)) {
            return true;
        }
        target = path + '.' + QString::number(i) + ".bad";
    }
    return QFile::copy(path, target);
}

void Settings::setState(const QJsonObject &state)
{
    if (state == m_state) {
        return;
    }
    m_state = state;
    m_dirty = true;
    m_timer.start();
}

void Settings::flush()
{
    m_timer.stop();
    if (!m_dirty) {
        return;
    }
    m_dirty = false;
    if (!write(m_path, m_state)) {
        warn(tr("Cannot save state; changes remain in memory."));
        return;
    }
    ++m_writes;
}

bool Settings::write(const QString &path, const QJsonObject &state)
{
    QSaveFile file(path);
    const auto data = QJsonDocument(state).toJson();
    return QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly)
        && file.write(data) == data.size() && file.commit();
}

bool Settings::commit(const QJsonObject &state, const std::function<bool()> &finish)
{
    // Keep the exact previous inode until the other file and effect have succeeded.
    // A failed operation must also leave any debounced edit pending in memory.
    const QFileInfo info(m_path);
    const bool original = info.exists();
    const auto path = QFile::encodeName(m_path);
    const auto undo = path + "." + QUuid::createUuid().toByteArray(QUuid::Id128);
    if (info.isSymLink() || (original && (!info.isFile() || ::link(path, undo) != 0))) {
        return false;
    }
    if (!write(m_path, state)) {
        if (original) {
            ::unlink(undo);
        }
        return false;
    }
    if (!finish()) {
        if ((original ? ::rename(undo, path) : ::unlink(path)) != 0) {
            qWarning().noquote() << tr("Cannot restore settings after a failed profile operation.");
        }
        return false;
    }
    if (original) {
        ::unlink(undo);
    }
    m_timer.stop();
    m_dirty = false;
    m_state = state;
    ++m_writes;
    return true;
}
