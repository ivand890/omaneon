// Theme watching follows Omacut (MIT, David Heinemeier Hansson).
#include "theme.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <cmath>

Theme::Theme(const QString &directory, QObject *parent, const QString &hyprctl, bool window)
    : QObject(parent),
      m_directory(!directory.isEmpty() ? directory : qEnvironmentVariable("OMANEON_THEME_DIR",
          QDir::homePath() + "/.local/state/omarchy/current")) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(80);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_debounce.start(); });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { m_debounce.start(); });
    connect(&m_debounce, &QTimer::timeout, this, &Theme::reload);

    // Corners follow Hyprland's effective rounding, which themes and personal
    // overrides can both set, so ask hyprctl rather than reading its config.
    // Without Hyprland the corners stay sharp, like Omarchy's default.
    m_hyprctl = !window ? QString() : !hyprctl.isEmpty() ? hyprctl
              : directory.isEmpty() && !qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE")
                  ? QStandardPaths::findExecutable("hyprctl") : QString();
    m_roundingTimeout.setSingleShot(true);
    m_roundingTimeout.setInterval(500);
    connect(&m_roundingTimeout, &QTimer::timeout, &m_roundingProcess, &QProcess::kill);
    connect(&m_roundingProcess, &QProcess::errorOccurred, this, [this] { m_roundingTimeout.stop(); });
    connect(&m_roundingProcess, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        m_roundingTimeout.stop();
        const auto value = QJsonDocument::fromJson(m_roundingProcess.readAllStandardOutput()).object().value("int");
        if (code != 0 || status != QProcess::NormalExit || !value.isDouble() || value.toInt(-1) < 0)
            return;
        if (value.toInt() != m_radius) {
            m_radius = value.toInt();
            emit changed();
        }
    });
    m_roundingPoll.setInterval(1000);
    connect(&m_roundingPoll, &QTimer::timeout, this, &Theme::refreshRounding);
    if (!m_hyprctl.isEmpty())
        m_roundingPoll.start();
    reload();
}

Theme::~Theme() {
    if (m_roundingProcess.state() != QProcess::NotRunning) {
        m_roundingProcess.kill();
        m_roundingProcess.waitForFinished(1000);
    }
}

void Theme::refreshRounding() {
    if (m_hyprctl.isEmpty() || m_roundingProcess.state() != QProcess::NotRunning)
        return;
    m_roundingProcess.start(m_hyprctl, {"-j", "getoption", "decoration:rounding"});
    m_roundingTimeout.start();
}

QStringList Theme::colorKeys()
{
    return {"red", "yellow", "orange", "green", "cyan", "blue", "magenta"};
}

QJsonObject Theme::readPalette(const QString &path)
{
    QJsonObject result{{"mode", "dark"}, {"accent", "#ffd60a"}, {"background", "#000000"},
                       {"foreground", "#ffffff"}, {"red", "#ff5555"}, {"yellow", "#ffff55"},
                       {"orange", "#ffaa55"}, {"green", "#55ff55"}, {"cyan", "#55ffff"},
                       {"blue", "#5555ff"}, {"magenta", "#ff55ff"}};
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly)) {
        return result;
    }
    const QRegularExpression line(
        R"re(^\s*([a-z][a-z0-9_]*)\s*=\s*(["'])(.*?)\2\s*(?:#.*)?$)re");
    const QRegularExpression hex("^#(?:[0-9a-fA-F]{3}|[0-9a-fA-F]{6})$");
    const QRegularExpression numbered("^color(?:[0-9]|1[0-5])$");
    QJsonObject supplied;
    for (const auto &text : QString::fromUtf8(file.readAll()).split('\n')) {
        const auto match = line.match(text);
        const auto key = match.captured(1);
        const auto value = match.captured(3);
        if (!match.hasMatch() || (!result.contains(key) && !numbered.match(key).hasMatch())) {
            continue;
        }
        if (key == "mode") {
            if (value == "dark" || value == "light") {
                result.insert(key, value);
            }
        } else if (hex.match(value).hasMatch()) {
            supplied.insert(key, QColor(value).name());
        }
    }
    const QMap<QString, QString> ansiColors{{"red", "color1"}, {"green", "color2"},
        {"yellow", "color3"}, {"blue", "color4"}, {"magenta", "color5"},
        {"cyan", "color6"}, {"accent", "color4"}, {"background", "color0"},
        {"foreground", "color7"}};
    for (auto it = ansiColors.begin(); it != ansiColors.end(); ++it) {
        if (!supplied.contains(it.key()) && supplied.contains(it.value())) {
            result.insert(it.key(), supplied.value(it.value()));
        }
    }
    for (auto it = supplied.begin(); it != supplied.end(); ++it) {
        if (result.contains(it.key())) {
            result.insert(it.key(), it.value());
        }
    }
    if (!supplied.contains("orange") && !supplied.isEmpty()) {
        const QColor red(result.value("red").toString());
        const QColor yellow(result.value("yellow").toString());
        result.insert("orange", QColor((red.red() + yellow.red()) / 2,
            (red.green() + yellow.green()) / 2, (red.blue() + yellow.blue()) / 2).name());
    }
    return result;
}

QString Theme::readAccent(const QString &path, const QString &fallback)
{
    QFile file(path);
    if (!file.exists()) {
        return fallback;
    }
    return readPalette(path).value("accent").toString();
}

// Black or white, whichever reads on the accent (WCAG relative luminance).
QString Theme::accentForeground() const {
    const QColor c(m_accent);
    auto linear = [](double v) { return v <= .04045 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4); };
    const double luminance = .2126 * linear(c.redF()) + .7152 * linear(c.greenF()) + .0722 * linear(c.blueF());
    return luminance > .179 ? "black" : "white";
}

void Theme::reload() {
    refreshRounding();
    const auto paths = m_watcher.files() + m_watcher.directories();
    if (!paths.isEmpty())
        m_watcher.removePaths(paths);

    // A theme switch replaces symlinks and files, so watch the parents too and
    // re-arm after every change. Watching the nearest existing ancestor means
    // installing Omarchy later works without restarting the app.
    QString ancestor = m_directory;
    while (!QFileInfo::exists(ancestor) && ancestor != "/")
        ancestor = QFileInfo(ancestor).absolutePath();
    QStringList candidates{ancestor, QFileInfo(ancestor).absolutePath(), m_directory,
                           m_directory + "/theme", m_directory + "/theme/colors.toml",
                           m_directory + "/theme.name", m_directory + "/theme.generation"};
    candidates.removeDuplicates();
    for (const auto &path : candidates)
        if (QFileInfo::exists(path))
            m_watcher.addPath(path);

    const auto palette = readPalette(m_directory + "/theme/colors.toml");
    QFile nameFile(m_directory + "/theme.name");
    QString name;
    if (nameFile.open(QIODevice::ReadOnly)) {
        name = QString::fromUtf8(nameFile.readAll()).trimmed();
    }
    if (palette != m_palette || name != m_name) {
        m_palette = palette;
        m_name = name;
        m_accent = palette.value("accent").toString();
        emit changed();
    }
}
