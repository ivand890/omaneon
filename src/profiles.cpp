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
#include <QUuid>
#include <algorithm>

namespace {
bool validId(const QString &id)
{
    static const QRegularExpression pattern(QRegularExpression::anchoredPattern("[0-9a-f]{32}"));
    return pattern.match(id).hasMatch();
}

Layout::Order storedOrder(const QJsonObject &layout)
{
    Layout::Order order;
    Layout::orderFromJson(layout.value("order"), &order, [](const auto &) { return true; });
    return order;
}

// Automatic placements may have no geometry in the snapshot. Their IDs
// still participate in the implicit part of the stack.
Layout::Items orderTargets(const QJsonObject &layout, const QJsonArray &devices)
{
    Layout::Items items;
    const auto zones = layout.value("zones").toObject();
    const auto names = layout.value("zoneNames").toObject();
    for (const auto &value : devices) {
        const auto id = value.toString();
        const auto state = zones.value(id).toObject();
        if (state.value("split").toBool()) {
            const auto placed = state.value("placements").toObject().keys();
            for (const auto &zone : placed + names.value(id).toObject().keys()) {
                items.insert({id, zone}, {});
            }
        } else {
            items.insert({id, {}}, {});
        }
    }
    return items;
}

Layout::Order restoredOrder(const QJsonObject &saved, const QJsonArray &known,
                            const QJsonObject &layout, const QJsonObject &rememberedNames)
{
    const auto savedOrder = storedOrder(saved);
    const auto previous = storedOrder(layout);
    if (previous.isEmpty() && savedOrder.isEmpty()) {
        return {};
    }
    auto newer = rememberedNames.keys() + layout.value("placements").toObject().keys()
        + layout.value("zones").toObject().keys();
    newer.removeDuplicates();
    newer.removeIf([&](const auto &id) { return known.contains(id); });
    if (newer.isEmpty()) {
        return savedOrder;
    }

    // Use the restored split state, so a former parent or its former zones
    // cannot take slots in the merged stack.
    const auto items = orderTargets(saved, known);
    auto all = orderTargets(layout, QJsonArray::fromStringList(newer));
    all.insert(items);
    const auto order = Layout::mergeOrder(all, Layout::stackingOrder(all, previous),
                                          Layout::stackingOrder(items, savedOrder));
    if (order.size() <= Layout::MaxOrder) {
        return order;
    }
    // If the exact merge cannot fit, prioritize the saved profile and keep
    // as many newer entries as the limit allows.
    auto remaining = previous;
    Layout::removeTargets(remaining, [&](const auto &target) { return known.contains(target.device); });
    return remaining.last(qMin(remaining.size(), Layout::MaxOrder - savedOrder.size())) + savedOrder;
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
        || !Layout::zonesFromJson(layout.value("zones").toObject(), &parsed.zones, nullptr)
        || !parsed.loadGroups(layout)
        || !parsed.loadOrder(layout)
        || !parsed.loadHidden(layout)) {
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
        if (!geometry.groups.isEmpty()) {
            layout.insert("groups", Layout::groupsToJson(geometry.groups));
        }
        if (!geometry.hidden.empty()) {
            layout.insert("hidden", Layout::hiddenToJson(geometry.hidden));
        } else {
            layout.remove("hidden");
        }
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
    const auto known = profile.value("knownDevices").toArray();
    auto relevant = layout.value("groups").toObject();
    for (auto it = relevant.begin(); it != relevant.end();) {
        const auto members = it.value().toObject().value("members").toArray();
        if (std::none_of(members.begin(), members.end(), [&](const QJsonValue &member) {
                return known.contains(member.toObject().value("id"));
            })) {
            it = relevant.erase(it);
        } else {
            ++it;
        }
    }
    if (relevant != geometry.value("groups").toObject()) {
        return false;
    }
    Layout::Hidden currentHidden, savedHidden;
    const auto accept = [&](const Layout::Target &target) { return known.contains(target.device); };
    Layout::hiddenFromJson(layout.value("hidden"), &currentHidden, accept);
    Layout::hiddenFromJson(geometry.value("hidden"), &savedHidden, accept);
    if (currentHidden != savedHidden) {
        return false;
    }
    if (geometry.value("order") == layout.value("order")) {
        return true;
    }
    const auto items = orderTargets(geometry, known);
    return Layout::stackingOrder(items, storedOrder(layout))
        == Layout::stackingOrder(items, storedOrder(geometry));
}

void Profiles::restore(const QJsonObject &profile, QJsonObject *output, QJsonObject *layout,
                       const QJsonArray &connected)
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
    auto rememberedNames = layout->value("names").toObject();
    for (const auto &value : connected) {
        const auto device = value.toObject();
        rememberedNames.insert(device.value("id").toString(), device.value("name"));
    }
    for (const QString field : {"placements", "zones", "names", "zoneNames"}) {
        const auto current = layout->value(field).toObject();
        auto entries = merge(current, saved.value(field).toObject());
        // A profile saved before a rename or shape may lack the plugin labels needed while unplugged.
        if (field == "names" || field == "zoneNames") {
            QSet<QString> keep;
            for (const auto &key : {"customZoneNames", "shapes", "zoneShapes"}) {
                for (const auto &id : layout->value(key).toObject().keys()) {
                    keep.insert(id);
                }
            }
            for (const auto &id : keep) {
                if (field == "names" && current.contains(id)) {
                    entries.insert(id, current.value(id));
                } else if (field == "zoneNames") {
                    auto labels = entries.value(id).toObject();
                    const auto remembered = current.value(id).toObject();
                    for (auto it = remembered.begin(); it != remembered.end(); ++it) {
                        labels.insert(it.key(), it.value());
                    }
                    if (!labels.isEmpty()) {
                        entries.insert(id, labels);
                    }
                }
            }
        }
        if (entries.isEmpty() && !saved.contains(field)) {
            layout->remove(field);
        } else {
            layout->insert(field, entries);
        }
    }
    // Split mixed groups at the snapshot boundary. A surviving group of newer
    // devices may share its original ID with one being restored.
    auto groups = saved.value("groups").toObject();
    const auto current = layout->value("groups").toObject();
    for (auto it = current.begin(); it != current.end(); ++it) {
        auto group = it.value().toObject();
        QJsonArray remaining;
        for (const auto &member : group.value("members").toArray()) {
            if (!known.contains(member.toObject().value("id"))) {
                remaining.append(member);
            }
        }
        if (remaining.size() >= 2) {
            group.insert("members", remaining);
            const auto id = groups.contains(it.key()) ? QUuid::createUuid().toString(QUuid::Id128) : it.key();
            groups.insert(id, group);
        }
    }
    if (groups.isEmpty()) {
        layout->remove("groups");
    } else {
        layout->insert("groups", groups);
    }
    const auto order = restoredOrder(saved, known, *layout, rememberedNames);
    if (order.isEmpty()) {
        layout->remove("order");
    } else {
        // A previously implicit automatic target now needs a remembered label
        // so validation can identify it after a restart, even while unplugged.
        auto names = layout->value("names").toObject();
        for (const auto &target : order) {
            if (target.zone.isEmpty() && !names.contains(target.device)) {
                names.insert(target.device, rememberedNames.value(target.device).toString(target.device));
            }
        }
        layout->insert("names", names);
        layout->insert("order", Layout::orderToJson(order));
    }
    // Validate the merged set as a whole before committing the profile.
    // Silently truncating it could reveal devices added after the snapshot.
    auto hidden = saved.value("hidden").toArray();
    for (const auto &entry : layout->value("hidden").toArray()) {
        if (!known.contains(entry.toObject().value("id"))) {
            hidden.append(entry);
        }
    }
    if (hidden.isEmpty()) {
        layout->remove("hidden");
    } else {
        layout->insert("hidden", hidden);
    }
}
