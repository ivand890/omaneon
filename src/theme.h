#pragma once

#include <QColor>
#include <QFileSystemWatcher>
#include <QObject>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>

class Theme : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString accent READ accent NOTIFY changed)
    Q_PROPERTY(QString accentForeground READ accentForeground NOTIFY changed)
    Q_PROPERTY(QString accentText READ accentText NOTIFY changed)
    Q_PROPERTY(bool light READ light NOTIFY changed)
    Q_PROPERTY(QString background READ background NOTIFY changed)
    Q_PROPERTY(QString surface READ surface NOTIFY changed)
    Q_PROPERTY(QString selection READ selection NOTIFY changed)
    Q_PROPERTY(QString border READ border NOTIFY changed)
    Q_PROPERTY(QString foreground READ foreground NOTIFY changed)
    Q_PROPERTY(QString secondaryText READ secondaryText NOTIFY changed)
    Q_PROPERTY(QString warning READ warning NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(int radius READ radius NOTIFY changed)

public:
    struct UiPalette {
        bool light = false;
        QString background;
        QString surface;
        QString selection;
        QString border;
        QString foreground;
        QString secondaryText;
        QString accentText;
        QString warning;
        QString error;

        bool operator==(const UiPalette &other) const;
        bool operator!=(const UiPalette &other) const { return !(*this == other); }
    };

    explicit Theme(const QString &currentDirectory = {}, QObject *parent = nullptr, const QString &hyprctl = {},
                   bool window = true);
    ~Theme() override;

    QString accent() const { return m_accent; }
    QString accentForeground() const;
    QString accentText() const { return m_ui.accentText; }
    bool light() const { return m_ui.light; }
    QString background() const { return m_ui.background; }
    QString surface() const { return m_ui.surface; }
    QString selection() const { return m_ui.selection; }
    QString border() const { return m_ui.border; }
    QString foreground() const { return m_ui.foreground; }
    QString secondaryText() const { return m_ui.secondaryText; }
    QString warning() const { return m_ui.warning; }
    QString error() const { return m_ui.error; }
    int radius() const { return m_radius; }

    QJsonObject palette() const { return m_palette; }
    QString name() const { return m_name; }
    static QStringList colorKeys();
    static QJsonObject readPalette(const QString &path);
    static UiPalette readUiPalette(const QString &path);
    static QString readAccent(const QString &path, const QString &fallback = "#FFD60A");
    static double relativeLuminance(const QColor &color);
    static double contrastRatio(const QColor &a, const QColor &b);

signals:
    void changed();

private:
    void reload();
    void refreshRounding();

    QJsonObject m_palette;
    UiPalette m_ui;
    QString m_name;
    QString m_directory;
    QString m_accent = "#FFD60A";
    bool m_window = true;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QString m_hyprctl;
    int m_radius = 0;
    QProcess m_roundingProcess;
    QTimer m_roundingPoll, m_roundingTimeout;
};
