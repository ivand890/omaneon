#pragma once

#include <QFileSystemWatcher>
#include <QObject>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>

class Theme : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString accent READ accent NOTIFY changed)
    Q_PROPERTY(QString accentForeground READ accentForeground NOTIFY changed)
    Q_PROPERTY(int radius READ radius NOTIFY changed)

public:
    explicit Theme(const QString &currentDirectory = {}, QObject *parent = nullptr, const QString &hyprctl = {},
                   bool window = true);
    ~Theme() override;

    QString accent() const { return m_accent; }
    QString accentForeground() const;
    int radius() const { return m_radius; }

    QJsonObject palette() const { return m_palette; }
    QString name() const { return m_name; }
    static QStringList colorKeys();
    static QJsonObject readPalette(const QString &path);
    static QString readAccent(const QString &path, const QString &fallback = "#FFD60A");

signals:
    void changed();

private:
    void reload();
    void refreshRounding();

    QJsonObject m_palette;
    QString m_name;
    QString m_directory;
    QString m_accent = "#FFD60A";
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QString m_hyprctl;
    int m_radius = 0;
    QProcess m_roundingProcess;
    QTimer m_roundingPoll, m_roundingTimeout;
};
