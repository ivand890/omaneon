#include "profiles.h"
#include "hostconfig.h"
#include "layout.h"
#include "outputcorrection.h"
#include "settings.h"
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace {
bool validId(const QString &id)
{
    static const QRegularExpression pattern(QRegularExpression::anchoredPattern("[0-9a-f]{32}"));
    return pattern.match(id).hasMatch();
}

bool validProfile(const QJsonObject &profile, Layout *geometry = nullptr)
{
    const auto name = profile.value("name").toString();
    if (profile.value("version") != 1 || !Profiles::validName(name) || name != name.trimmed()
        || profile.value("effect").toString().isEmpty() || !profile.value("parameters").isObject()
        || !profile.value("knownDevices").isArray()) {
        return false;
    }
    const auto parameters = profile.value("parameters").toObject();
    for (auto it = parameters.begin(); it != parameters.end(); ++it) {
        if (it.key().isEmpty() || !(it.value().isBool() || it.value().isDouble() || it.value().isString())) {
            return false;
        }
    }
    QSet<QString> known;
    for (const auto &value : profile.value("knownDevices").toArray()) {
        const auto id = value.toString();
        if (id.isEmpty() || known.contains(id)) {
            return false;
        }
        known.insert(id);
    }
    auto output = profile.value("output").toObject();
    const auto devices = output.take("devices");
    if (!devices.isObject() || output.keys() != OutputCorrection::defaults().keys()) {
        return false;
    }
    const auto validValues = [](const QJsonObject &values) {
        for (auto it = values.begin(); it != values.end(); ++it) {
            if (!OutputCorrection::valid(it.key(), it.value())) {
                return false;
            }
        }
        return !values.isEmpty();
    };
    if (!validValues(output)) {
        return false;
    }
    const auto overrides = devices.toObject();
    for (auto it = overrides.begin(); it != overrides.end(); ++it) {
        if (!known.contains(it.key()) || !validValues(it.value().toObject())) {
            return false;
        }
    }
    const auto layout = profile.value("layout").toObject();
    Layout parsed;
    if (layout.value("version") != 1 || !layout.value("placements").isObject()
        || !Layout::fromJson(layout.value("placements").toObject(), &parsed, nullptr)
        || !Layout::zonesFromJson(layout.value("zones").toObject(), &parsed.zones, nullptr)) {
        return false;
    }
    for (const QString field : {"placements", "zones", "names", "zoneNames"}) {
        if (layout.contains(field) && !layout.value(field).isObject()) {
            return false;
        }
        const auto entries = layout.value(field).toObject();
        for (auto it = entries.begin(); it != entries.end(); ++it) {
            if (!known.contains(it.key()) || (field == "names" && !it.value().isString())) {
                return false;
            }
            if (field == "zoneNames") {
                const auto labels = it.value().toObject();
                if (!it.value().isObject() || !std::all_of(labels.begin(), labels.end(),
                        [](const QJsonValue &v) { return v.isString(); })) {
                    return false;
                }
            }
        }
    }
    if (geometry) {
        *geometry = parsed;
    }
    return true;
}
}

bool Profiles::validName(const QString &name)
{
    const auto trimmed = name.trimmed();
    return !trimmed.isEmpty() && trimmed.isValidUtf16() && trimmed.toUcs4().size() <= 64
        && std::none_of(name.begin(), name.end(), [](QChar c) {
            return c.category() == QChar::Other_Control;
        });
}

Profiles::Profiles() : m_directory(HostConfig::directory() + "/profiles")
{
    if (QFileInfo(m_directory).isSymLink()) {
        qWarning().noquote() << QObject::tr("Ignoring symbolic link at %1.").arg(m_directory);
        return;
    }
    const QDir directory(m_directory);
    for (const auto &entry : directory.entryInfoList(QDir::Files | QDir::NoSymLinks, QDir::Name)) {
        if (entry.suffix() != "json" || !validId(entry.completeBaseName())) {
            continue;
        }
        QFile file(entry.filePath());
        if (!file.open(QIODevice::ReadOnly)) {
            qWarning().noquote() << QObject::tr("Cannot read profile %1.").arg(file.fileName());
            continue;
        }
        auto profile = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        Layout geometry;
        if (!validProfile(profile, &geometry) || !find(profile.value("name").toString()).isEmpty()) {
            qWarning().noquote() << QObject::tr("Ignoring invalid profile %1.").arg(file.fileName());
            if (!Settings::backupFile(file.fileName())) {
                qWarning().noquote() << QObject::tr("Cannot back up profile %1.").arg(file.fileName());
            }
            continue;
        }
        // An edited file may spell the same geometry differently, such as a rotation of 360.
        auto layout = profile.value("layout").toObject();
        layout.insert("placements", geometry.toJson());
        layout.insert("zones", geometry.zonesToJson());
        profile.insert("layout", layout);
        m_profiles.insert(entry.completeBaseName(), profile);
    }
}

QString Profiles::find(const QString &name) const
{
    for (auto it = m_profiles.begin(); it != m_profiles.end(); ++it) {
        if (name.compare(it.value().value("name").toString(), Qt::CaseInsensitive) == 0) {
            return it.key();
        }
    }
    return {};
}

QJsonArray Profiles::list() const
{
    auto ids = m_profiles.keys();
    std::sort(ids.begin(), ids.end(), [this](const QString &a, const QString &b) {
        return get(a).value("name").toString().compare(get(b).value("name").toString(),
                                                       Qt::CaseInsensitive) < 0;
    });
    QJsonArray result;
    for (const auto &id : ids) {
        result.append(QJsonObject{{"id", id}, {"name", get(id).value("name")}});
    }
    return result;
}

bool Profiles::store(const QString &id, const QJsonObject &profile)
{
    const auto path = m_directory + '/' + id + ".json";
    if (!validId(id) || QFileInfo(m_directory).isSymLink() || QFileInfo(path).isSymLink()
        || !validProfile(profile) || !Settings::write(path, profile)) {
        return false;
    }
    m_profiles.insert(id, profile);
    return true;
}

bool Profiles::remove(const QString &id)
{
    const auto path = m_directory + '/' + id + ".json";
    if (!validId(id) || QFileInfo(m_directory).isSymLink() || QFileInfo(path).isSymLink()
        || !QFile::remove(path)) {
        return false;
    }
    m_profiles.remove(id);
    return true;
}

bool Profiles::matches(const QJsonObject &profile, const QJsonObject &output,
                       const QJsonObject &layout)
{
    const auto saved = profile.value("output").toObject();
    for (auto it = saved.begin(); it != saved.end(); ++it) {
        if (it.key() != "devices" && output.value(it.key()) != it.value()) {
            return false;
        }
    }
    const auto geometry = profile.value("layout").toObject();
    for (const auto &value : profile.value("knownDevices").toArray()) {
        const auto id = value.toString();
        if (saved.value("devices").toObject().value(id) != output.value("devices").toObject().value(id)) {
            return false;
        }
        for (const auto &field : {"placements", "zones"}) {
            if (geometry.value(field).toObject().value(id) != layout.value(field).toObject().value(id)) {
                return false;
            }
        }
    }
    return true;
}

void Profiles::restore(const QJsonObject &profile, QJsonObject *output, QJsonObject *layout)
{
    // Inserting Undefined removes a previous override or placement. Do this only
    // for devices the snapshot knows, including those currently unplugged.
    const auto known = profile.value("knownDevices").toArray();
    const auto merge = [&known](QJsonObject current, const QJsonObject &saved) {
        for (const auto &value : known) {
            const auto id = value.toString();
            current.insert(id, saved.value(id));
        }
        return current;
    };
    const auto devices = output->value("devices").toObject();
    *output = profile.value("output").toObject();
    output->insert("devices", merge(devices, output->value("devices").toObject()));
    const auto saved = profile.value("layout").toObject();
    for (const QString field : {"placements", "zones", "names", "zoneNames"}) {
        const auto entries = merge(layout->value(field).toObject(), saved.value(field).toObject());
        if (entries.isEmpty() && !saved.contains(field)) {
            layout->remove(field);
        } else {
            layout->insert(field, entries);
        }
    }
}
