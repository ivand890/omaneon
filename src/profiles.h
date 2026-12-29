#pragma once

#include <QJsonObject>
#include <QMap>

class Profiles
{
public:
    Profiles();
    static bool validName(const QString &name);
    QString find(const QString &name) const;
    QJsonObject get(const QString &id) const { return m_profiles.value(id); }
    QJsonArray list() const;
    bool store(const QString &id, const QJsonObject &profile);
    bool remove(const QString &id);

    static bool matches(const QJsonObject &profile, const QJsonObject &output,
                        const QJsonObject &layout);
    static void restore(const QJsonObject &profile, QJsonObject *output, QJsonObject *layout,
                        const QJsonArray &connected);
private:
    QString m_directory;
    QMap<QString, QJsonObject> m_profiles;
};
