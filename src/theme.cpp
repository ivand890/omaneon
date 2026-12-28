// Theme watching follows Omacut (MIT, David Heinemeier Hansson).
#include "theme.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QStandardPaths>
#include <algorithm>
#include <cmath>

namespace {
constexpr double TextContrastMinimum = 4.5;

QColor blend(const QColor &from, const QColor &to, double t)
{
    return QColor(qRound(from.red() + (to.red() - from.red()) * t),
                  qRound(from.green() + (to.green() - from.green()) * t),
                  qRound(from.blue() + (to.blue() - from.blue()) * t));
}

double minContrast(const QColor &color, const QList<QColor> &surfaces)
{
    double lowest = 21.0;
    for (const auto &surface : surfaces) {
        lowest = std::min(lowest, Theme::contrastRatio(color, surface));
    }
    return lowest;
}

// Move color toward target by the smallest 8-bit step that reaches the required WCAG ratio.
QColor ensureContrast(const QColor &color, const QColor &target,
                      const QList<QColor> &surfaces, double minimum = TextContrastMinimum)
{
    if (minContrast(color, surfaces) >= minimum) {
        return color;
    }
    for (int step = 1; step <= 256; ++step) {
        const QColor candidate = blend(color, target, step / 256.0);
        if (minContrast(candidate, surfaces) >= minimum) {
            return candidate;
        }
    }
    return target;
}

struct FallbackPalette {
    QColor background;
    QColor surface;
    QColor selection;
    QColor border;
    QColor foreground;
    QColor secondaryText;
    QColor accent;
    QColor warning;
    QColor error;
};

// Documented interface fallback palettes (see docs/ARCHITECTURE.md).
FallbackPalette fallbackPalette(bool light)
{
    if (light) {
        return {QColor("#f6f6f8"), QColor("#eaeaf0"), QColor("#d8d8e2"),
                QColor("#b4b4c0"), QColor("#16161a"), QColor("#52525c"),
                QColor("#ffd60a"), QColor("#8a5600"), QColor("#b81d24")};
    }
    return {QColor("#0e0e10"), QColor("#1c1c20"), QColor("#292930"),
            QColor("#3d3d46"), QColor("#f0f0f2"), QColor("#a8a8b2"),
            QColor("#ffd60a"), QColor("#f0c05a"), QColor("#ff8080")};
}
}

bool Theme::UiPalette::operator==(const UiPalette &other) const
{
    return light == other.light && background == other.background && surface == other.surface
        && selection == other.selection && border == other.border && foreground == other.foreground
        && secondaryText == other.secondaryText && accentText == other.accentText
        && warning == other.warning && error == other.error;
}

Theme::Theme(const QString &directory, QObject *parent, const QString &hyprctl, bool window)
    : QObject(parent),
      m_directory(!directory.isEmpty() ? directory : qEnvironmentVariable("OMANEON_THEME_DIR",
          QDir::homePath() + "/.local/state/omarchy/current")),
      m_window(window) {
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

double Theme::relativeLuminance(const QColor &color)
{
    auto linear = [](double v) { return v <= .04045 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4); };
    return .2126 * linear(color.redF()) + .7152 * linear(color.greenF()) + .0722 * linear(color.blueF());
}

double Theme::contrastRatio(const QColor &a, const QColor &b)
{
    const double la = relativeLuminance(a);
    const double lb = relativeLuminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

Theme::UiPalette Theme::readUiPalette(const QString &path)
{
    QMap<QString, QString> supplied;
    QString mode;
    QFile file(path);
    if (!path.isEmpty() && file.open(QIODevice::ReadOnly)) {
        const QRegularExpression line(
            R"re(^\s*([a-z][a-z0-9_]*)\s*=\s*(["'])(.*?)\2\s*(?:#.*)?$)re");
        const QRegularExpression hex("^#(?:[0-9a-fA-F]{3}|[0-9a-fA-F]{6})$");
        for (const auto &text : QString::fromUtf8(file.readAll()).split('\n')) {
            const auto match = line.match(text);
            if (!match.hasMatch()) {
                continue;
            }
            const auto key = match.captured(1);
            const auto value = match.captured(3);
            if (key == "mode") {
                if (value == "dark" || value == "light") {
                    mode = value;
                }
            } else if (hex.match(value).hasMatch()) {
                supplied.insert(key, QColor(value).name());
            }
        }
    }

    auto pick = [&](std::initializer_list<const char *> keys) -> QColor {
        for (const char *key : keys) {
            const auto it = supplied.constFind(QString::fromLatin1(key));
            if (it != supplied.constEnd()) {
                return QColor(it.value());
            }
        }
        return {};
    };

    const QColor rawBackground = pick({"background", "color0"});
    const bool light = !mode.isEmpty() ? (mode == "light")
        : (rawBackground.isValid() && relativeLuminance(rawBackground) > .179);
    const auto fallback = fallbackPalette(light);

    const QColor background = rawBackground.isValid() ? rawBackground : fallback.background;
    const QColor extreme = relativeLuminance(background) > .179 ? QColor(Qt::black) : QColor(Qt::white);

    const QColor rawForeground = pick({"foreground", "color7"});
    const QColor foreground = ensureContrast(
        rawForeground.isValid() ? rawForeground : fallback.foreground, extreme, {background});

    // Panels step away from the window background: lighter in dark themes, darker in light themes.
    const QColor rawSurface = light
        ? pick({"dark_background", "lighter_background"})
        : pick({"lighter_background"});
    QColor surface;
    if (rawSurface.isValid() && rawSurface != background) {
        surface = rawSurface;
    } else if (!rawBackground.isValid()) {
        surface = fallback.surface;
    } else {
        surface = blend(background, foreground, light ? 0.06 : 0.08);
    }
    surface = ensureContrast(surface, background, {foreground});

    const QColor rawSelection = pick({"selection"});
    QColor selection = rawSelection.isValid() ? rawSelection
        : (!rawBackground.isValid() ? fallback.selection : blend(background, foreground, 0.16));
    selection = ensureContrast(selection, background, {foreground});

    const QColor rawBorder = pick({"muted", "color8"});
    QColor border = rawBorder.isValid() ? rawBorder
        : (!rawBackground.isValid() ? fallback.border : blend(background, foreground, 0.28));
    if (contrastRatio(border, surface) < 1.25 && contrastRatio(border, background) < 1.25) {
        border = ensureContrast(border, foreground, {surface}, 1.35);
    }

    const QList<QColor> textSurfaces{background, surface, selection};
    // Near a mid-tone background, black or white may read on the background but not on a
    // panel. The foreground was already checked against every surface.
    const QColor textTarget = minContrast(extreme, textSurfaces) >= TextContrastMinimum
        ? extreme : foreground;
    QColor rawSecondary;
    if (light) {
        const QColor lightForeground = pick({"light_foreground"});
        if (lightForeground.isValid() && lightForeground != foreground) {
            rawSecondary = lightForeground;
        } else {
            rawSecondary = pick({"dark_foreground", "muted", "color8"});
        }
    } else {
        rawSecondary = pick({"dark_foreground", "muted", "color8"});
    }
    const QColor secondaryCandidate = rawSecondary.isValid() ? rawSecondary
        : ((!rawBackground.isValid() && !rawForeground.isValid())
            ? fallback.secondaryText : blend(foreground, background, 0.30));
    QColor secondaryText = ensureContrast(secondaryCandidate, foreground, textSurfaces);
    if (minContrast(secondaryText, textSurfaces) < TextContrastMinimum) {
        secondaryText = ensureContrast(secondaryText, textTarget, textSurfaces);
    }

    const QColor rawAccent = pick({"accent", "color4"});
    const QColor accent = rawAccent.isValid() ? rawAccent : fallback.accent;
    const QColor accentText = ensureContrast(accent, textTarget, textSurfaces);

    const QList<QColor> bannerSurfaces{background, surface};
    QColor warningCandidate = pick({"yellow", "color3", "orange"});
    if (!warningCandidate.isValid()) {
        warningCandidate = fallback.warning;
    } else if (!light && minContrast(warningCandidate, bannerSurfaces) < TextContrastMinimum) {
        const QColor bright = pick({"bright_yellow", "color11"});
        if (bright.isValid()
            && minContrast(bright, bannerSurfaces) > minContrast(warningCandidate, bannerSurfaces)) {
            warningCandidate = bright;
        }
    }
    const QColor warning = ensureContrast(warningCandidate, textTarget, bannerSurfaces);

    QColor errorCandidate = pick({"red", "color1"});
    if (!errorCandidate.isValid()) {
        errorCandidate = fallback.error;
    } else if (!light && minContrast(errorCandidate, textSurfaces) < TextContrastMinimum) {
        const QColor bright = pick({"bright_red", "color9"});
        if (bright.isValid()
            && minContrast(bright, textSurfaces) > minContrast(errorCandidate, textSurfaces)) {
            errorCandidate = bright;
        }
    }
    const QColor error = ensureContrast(errorCandidate, textTarget, textSurfaces);

    return {light, background.name(), surface.name(), selection.name(), border.name(),
            foreground.name(), secondaryText.name(), accentText.name(),
            warning.name(), error.name()};
}

// Black or white, whichever reads on the accent (WCAG relative luminance).
QString Theme::accentForeground() const {
    return relativeLuminance(QColor(m_accent)) > .179 ? "black" : "white";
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

    const QString colorsPath = m_directory + "/theme/colors.toml";
    const auto palette = readPalette(colorsPath);
    const auto ui = readUiPalette(colorsPath);
    QFile nameFile(m_directory + "/theme.name");
    QString name;
    if (nameFile.open(QIODevice::ReadOnly)) {
        name = QString::fromUtf8(nameFile.readAll()).trimmed();
    }
    const bool uiChanged = ui != m_ui;
    m_ui = ui;
    if (palette != m_palette || name != m_name || (m_window && uiChanged)) {
        m_palette = palette;
        m_name = name;
        m_accent = palette.value("accent").toString();
        emit changed();
    }
}
