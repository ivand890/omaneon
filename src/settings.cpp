#include "settings.h"
#include "layout.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QDebug>

Settings::Settings(QObject *parent, const QString &fileName) : QObject(parent)
{
    QString directory = qEnvironmentVariable("OMANEON_CONFIG_DIR");
    if (!qEnvironmentVariableIsSet("OMANEON_CONFIG_DIR")) {
        QString base = qEnvironmentVariable("XDG_CONFIG_HOME");
        if (base.isEmpty()) {
            base = QDir::homePath() + "/.config";
        }
        directory = base + "/omaneon";
    }
    m_path = directory + '/' + fileName;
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
    QFile::remove(m_path + ".bad");
    QFile::copy(m_path, m_path + ".bad");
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
    QSaveFile file(m_path);
    const auto data = QJsonDocument(m_state).toJson();
    if (!QDir().mkpath(QFileInfo(m_path).absolutePath()) || !file.open(QIODevice::WriteOnly)
        || file.write(data) != data.size() || !file.commit()) {
        warn(tr("Cannot save state; changes remain in memory."));
        return;
    }
    ++m_writes;
}
