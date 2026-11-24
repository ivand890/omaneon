#pragma once

#include "audioanalyzer.h"
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <memory>
#include <functional>

class EffectRenderer
{
public:
    static constexpr int Width = 320;
    static constexpr int Height = 200;
    EffectRenderer();
    ~EffectRenderer();
    static QString chooseBackend(const QString &forced, bool headless,
                                 const std::function<bool()> &probe, QString *error);
    bool initialize(QString *error);
    static QStringList effectPaths();
    QJsonArray discover(const QStringList &paths);
    bool load(const QString &id, const QJsonObject &parameters, QString *error);
    bool loadFallback(QString *error, const QString &bundledPath = ":/effects/solid.qml");
    void setTheme(const QJsonObject &palette);
    QJsonArray catalog(const QJsonObject &remembered = {}) const;
    QImage render(double timeSeconds, const AudioValues &audio = {}, const QImage &screen = {});
    bool usesScreen() const;
    void clearScreen();
    bool usesAudio() const;
    bool animated() const;
    QString backend() const;
    QString id() const;
    QJsonObject state() const;
private:
    struct Private;
    std::unique_ptr<Private> d;
};
