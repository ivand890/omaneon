#pragma once

#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <memory>

class EffectRenderer
{
public:
    static constexpr int Width = 320;
    static constexpr int Height = 200;
    EffectRenderer();
    ~EffectRenderer();
    bool initialize(QString *error);
    static QStringList effectPaths();
    QJsonArray discover(const QStringList &paths);
    bool load(const QString &id, const QJsonObject &parameters, QString *error);
    QImage render(double timeSeconds);
    QString backend() const;
    QString id() const;
    QJsonObject state() const;
private:
    struct Private;
    std::unique_ptr<Private> d;
};
