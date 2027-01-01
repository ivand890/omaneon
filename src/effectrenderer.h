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
    static QString userEffectPath();
    QJsonArray discover(const QStringList &paths, const QString &userDirectory = {});
    bool load(const QString &id, const QJsonObject &parameters, QString *error);
    bool loadFallback(QString *error, const QString &bundledPath = ":/effects/solid.qml");
    void setTheme(const QJsonObject &palette);
    QJsonArray catalog(const QJsonObject &remembered = {}) const;
    QString userDirectory() const;
    bool activeIsUser() const;
    bool isBundled(const QString &id) const;
    QString filePath(const QString &id) const;
    QString exportPath(const QString &id) const;
    QJsonObject filterRemembered(const QString &id, const QJsonObject &remembered) const;
    bool importEffect(const QString &id, const QByteArray &bytes, bool replace,
                      const QJsonObject &remembered, QJsonObject *entry,
                      bool *reloadedActive, QString *code, QString *error);
    bool deleteEffect(const QString &id, bool *revealedBundled, QString *code, QString *error);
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
