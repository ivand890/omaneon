#include "layout.h"
#include <QObject>
#include <cmath>
#include <QtMath>

namespace {
// Each LED shows the average of its grid cell. A cell much wider than this mixes most
// of an effect's colors into one washed-out tone.
constexpr double MaxAutomaticCellWidth = 0.125;
// Splitting a minimum-size (0.02) device with up to 65536 cells or a rotated 4x4
// edge-hanging device produces smaller zones and centers outside [0, 1].
constexpr double MinDeviceSize = 0.02;
constexpr double MinZoneSize = 1e-7;
constexpr double MaxSize = 4.0;
constexpr double MinZoneCenter = -3.0;
constexpr double MaxZoneCenter = 4.0;
}

QJsonObject Layout::toJson() const
{
    QJsonObject json;
    for (auto it = placements.begin(); it != placements.end(); ++it) {
        const auto &p = it.value();
        json.insert(it.key(), QJsonObject{{"x", p.x}, {"y", p.y}, {"width", p.width},
                                         {"height", p.height}, {"rotation", p.rotation}});
    }
    return json;
}

QJsonObject Layout::zonesToJson() const
{
    QJsonObject result;
    for (auto it = zones.cbegin(); it != zones.cend(); ++it) {
        if (!it->split && it->placements.isEmpty()) {
            continue;
        }
        QJsonObject zonePlacements;
        for (auto z = it->placements.cbegin(); z != it->placements.cend(); ++z) {
            zonePlacements.insert(z.key(), json(z.value()));
        }
        result.insert(it.key(), QJsonObject{{"split", it->split}, {"placements", zonePlacements}});
    }
    return result;
}

bool Layout::placementFromJson(const QJsonObject &object, Placement *out, QString *error, bool zone)
{
    const QStringList fields{"x", "y", "width", "height", "rotation"};
    bool valid = object.size() == fields.size();
    for (const auto &field : fields) {
        valid = valid && object.value(field).isDouble()
            && std::isfinite(object.value(field).toDouble());
    }
    const Placement p{object.value("x").toDouble(), object.value("y").toDouble(),
                      object.value("width").toDouble(), object.value("height").toDouble(),
                      object.value("rotation").toDouble()};
    const double cx = p.x + p.width / 2;
    const double cy = p.y + p.height / 2;
    const double minSize = zone ? MinZoneSize : MinDeviceSize;
    const double minCenter = zone ? MinZoneCenter : 0.0;
    const double maxCenter = zone ? MaxZoneCenter : 1.0;
    if (!valid || p.width < minSize || p.width > MaxSize || p.height < minSize || p.height > MaxSize
        || cx < minCenter || cx > maxCenter || cy < minCenter || cy > maxCenter) {
        if (error) {
            *error = QObject::tr("Invalid placement");
        }
        return false;
    }
    *out = rotate(p, 0, false);
    return true;
}

bool Layout::fromJson(const QJsonObject &json, Layout *out, QString *error)
{
    QMap<QString, Placement> candidate;
    for (auto it = json.begin(); it != json.end(); ++it) {
        Placement p;
        QString detail;
        if (it.key().isEmpty() || !it.value().isObject()
            || !placementFromJson(it.value().toObject(), &p, &detail, false)) {
            if (error) {
                *error = QObject::tr("Invalid placement: %1").arg(it.key());
            }
            return false;
        }
        candidate.insert(it.key(), p);
    }
    out->placements = std::move(candidate);
    return true;
}

bool Layout::zonesFromJson(const QJsonObject &json, QMap<QString, ZoneLayout> *out, QString *error)
{
    QMap<QString, ZoneLayout> candidate;
    QString detail;
    for (auto it = json.begin(); it != json.end(); ++it) {
        const auto entry = it.value().toObject();
        if (it.key().isEmpty() || !entry.value("split").isBool()
            || !entry.value("placements").isObject()) {
            detail = QObject::tr("Invalid zone layout: %1").arg(it.key());
            continue;
        }
        ZoneLayout deviceZones;
        deviceZones.split = entry.value("split").toBool();
        const auto zonePlacements = entry.value("placements").toObject();
        for (auto z = zonePlacements.begin(); z != zonePlacements.end(); ++z) {
            Placement p;
            if (z.key().isEmpty() || !placementFromJson(z.value().toObject(), &p, nullptr, true)) {
                detail = QObject::tr("Invalid zone placement: %1/%2").arg(it.key(), z.key());
                continue;
            }
            deviceZones.placements.insert(z.key(), p);
        }
        candidate.insert(it.key(), std::move(deviceZones));
    }
    *out = std::move(candidate);
    if (error && !detail.isEmpty()) {
        *error = detail;
    }
    return detail.isEmpty();
}

Placement Layout::zonePlacementFromWhole(const QJsonObject &device, const QJsonObject &zone,
                                         const Placement &whole)
{
    const auto wholeSize = device.value("size").toArray();
    const double wholeW = wholeSize.size() == 2 ? wholeSize[0].toDouble() : 0;
    const double wholeH = wholeSize.size() == 2 ? wholeSize[1].toDouble() : 0;
    const auto zoneLeds = zone.value("leds").toArray();
    const auto zonePositions = zone.value("positions").toArray();
    const auto deviceLeds = device.value("leds").toArray();
    const auto zoneSize = zone.value("size").toArray();
    const double zoneW = zoneSize.size() == 2 ? zoneSize[0].toDouble() : 0;
    const double zoneH = zoneSize.size() == 2 ? zoneSize[1].toDouble() : 0;
    if (wholeW <= 0 || wholeH <= 0 || zoneW <= 0 || zoneH <= 0
        || zoneLeds.isEmpty() || zoneLeds.size() != zonePositions.size()) {
        // Empty zones have no cells in the whole grid; use the full rectangle until moved.
        return rotate(whole, 0, false);
    }
    // PluginHost guarantees that a zone is a rectangular part of the device grid,
    // so any of its LEDs tells where the zone starts.
    const auto first = deviceLeds.at(zoneLeds[0].toInt(-1)).toObject();
    const auto position = zonePositions[0].toArray();
    const double offsetX = first.value("x").toDouble() - position.at(0).toDouble();
    const double offsetY = first.value("y").toDouble() - position.at(1).toDouble();
    const double w = whole.width * (zoneW / wholeW);
    const double h = whole.height * (zoneH / wholeH);
    const QPointF localCenter((offsetX + zoneW / 2.0) / wholeW, (offsetY + zoneH / 2.0) / wholeH);
    const QPointF center = map(whole, localCenter);
    return rotate({center.x() - w / 2.0, center.y() - h / 2.0, w, h, whole.rotation}, 0, false);
}

Placement Layout::placement(const QString &id, const QJsonArray &devices) const
{
    if (placements.contains(id)) {
        return placements.value(id);
    }
    QStringList ids;
    double columns = 1;
    double rows = 1;
    for (const auto &value : devices) {
        const auto device = value.toObject();
        ids.append(device.value("id").toString());
        if (ids.last() == id) {
            const auto size = device.value("size").toArray();
            columns = qMax(1.0, size.at(0).toDouble());
            rows = qMax(1.0, size.at(1).toDouble());
        }
    }
    // Reserve the slots of saved devices too, so moving one never rearranges its neighbors.
    ids.removeDuplicates();
    ids.sort();
    const int count = qMax(1, ids.size());
    const int index = qMax(0, ids.indexOf(id));
    const int across = qCeil(std::sqrt(count));
    const int down = (count + across - 1) / across;
    const int row = index / across;
    const int inRow = qMin(across, count - row * across);
    const double cx = 0.5 + (index % across + 0.5 - inRow / 2.0) / across;
    const double cy = (row + 0.5) / down;

    // Leave gutters for labels and handles. Square LED cells on the 320x200 canvas
    // have different normalized widths and heights.
    const double aspect = (columns / rows) * (200.0 / 320.0);
    const double maxWidth = qMin(0.5, 0.8 / across);
    const double maxHeight = qMin(0.4, 0.7 / down);
    const double w = qMin(qMin(maxWidth, maxHeight * aspect), columns * MaxAutomaticCellWidth);
    const double h = w / aspect;
    const double width = qMax(MinDeviceSize, w);
    const double height = qMax(MinDeviceSize, h);
    return {cx - width / 2, cy - height / 2, width, height, 0};
}

Placement Layout::zonePlacement(const QString &deviceId, const QString &zoneId,
                                const QJsonArray &devices) const
{
    const auto it = zones.constFind(deviceId);
    if (it != zones.cend() && it->placements.contains(zoneId)) {
        return it->placements.value(zoneId);
    }
    const Placement whole = placement(deviceId, devices);
    for (const auto &value : devices) {
        const auto device = value.toObject();
        if (device.value("id") != deviceId) {
            continue;
        }
        for (const auto &zoneValue : device.value("zones").toArray()) {
            const auto zone = zoneValue.toObject();
            if (zone.value("id") == zoneId) {
                return zonePlacementFromWhole(device, zone, whole);
            }
        }
    }
    return whole;
}


QJsonObject Layout::json(const Placement &p)
{
    Layout layout;
    layout.placements.insert("p", p);
    return layout.toJson().value("p").toObject();
}

QJsonObject Layout::geometry(const QVariantMap &entry)
{
    auto object = QJsonObject::fromVariantMap(entry);
    for (const auto key : {"automatic", "name", "connected", "zoneLayout", "zoneNames"}) {
        object.remove(key);
    }
    return object;
}

Placement Layout::constrained(Placement p, bool snap, bool zone)
{
    const double minimum = zone ? MinZoneSize : MinDeviceSize;
    p.width = qBound(minimum, p.width, MaxSize);
    p.height = qBound(minimum, p.height, MaxSize);
    if (snap) {
        p.x = std::round(p.x * 40) / 40;
        p.y = std::round(p.y * 40) / 40;
    }
    const double low = zone ? MinZoneCenter : 0;
    const double high = zone ? MaxZoneCenter : 1;
    p.x = qBound(low - p.width / 2, p.x, high - p.width / 2);
    p.y = qBound(low - p.height / 2, p.y, high - p.height / 2);
    return rotate(p, 0, false);
}

QPointF Layout::map(const Placement &p, const QPointF &local)
{
    const double angle = qDegreesToRadians(p.rotation);
    const double x = (local.x() - 0.5) * p.width;
    const double y = (local.y() - 0.5) * p.height;
    return {p.x + p.width / 2 + x * std::cos(angle) - y * std::sin(angle),
            p.y + p.height / 2 + x * std::sin(angle) + y * std::cos(angle)};
}

QPolygonF Layout::polygon(const Placement &p)
{
    return {map(p, {0, 0}), map(p, {1, 0}), map(p, {1, 1}), map(p, {0, 1})};
}

QPointF Layout::ledPoint(const QJsonObject &device, const QJsonObject &led, const Placement &p)
{
    const auto size = device.value("size").toArray();
    if (size.size() != 2 || size[0].toDouble() <= 0 || size[1].toDouble() <= 0) {
        return {p.x, p.y};
    }
    const auto point = map(p, {(led.value("x").toDouble() + 0.5) / size[0].toDouble(),
                               (led.value("y").toDouble() + 0.5) / size[1].toDouble()});
    return {qBound(0.0, point.x(), 1.0), qBound(0.0, point.y(), 1.0)};
}

QStringList Layout::hits(const QMap<QString, Placement> &placements, const QPointF &point)
{
    QStringList result;
    for (auto it = placements.begin(); it != placements.end(); ++it) {
        if (polygon(it.value()).containsPoint(point, Qt::OddEvenFill)) {
            result.prepend(it.key());
        }
    }
    return result;
}

QString Layout::hit(const QMap<QString, Placement> &placements, const QPointF &point)
{
    return hits(placements, point).value(0);
}

Placement Layout::move(Placement p, QPointF delta, bool snap, bool zone)
{
    const auto original = p;
    p.x += delta.x();
    p.y += delta.y();
    p = constrained(p, snap, zone);
    if (zone && delta.x() == 0) {
        p.x = original.x;
    }
    if (zone && delta.y() == 0) {
        p.y = original.y;
    }
    return p;
}

Placement Layout::resize(Placement p, QPointF edges, QPointF delta, bool aspect, bool snap, bool zone)
{
    const double minimum = zone ? MinZoneSize : MinDeviceSize;
    const double low = zone ? MinZoneCenter : 0;
    const double high = zone ? MaxZoneCenter : 1;
    const Placement original = p;
    const double angle = qDegreesToRadians(p.rotation);
    const QPointF local(delta.x() * std::cos(angle) + delta.y() * std::sin(angle),
                        -delta.x() * std::sin(angle) + delta.y() * std::cos(angle));
    double w = qBound(minimum, p.width + edges.x() * local.x(), MaxSize);
    double h = qBound(minimum, p.height + edges.y() * local.y(), MaxSize);
    if (snap) {
        if (edges.x() != 0) {
            w = qBound(minimum, std::round(w * 40) / 40, MaxSize);
        }
        if (edges.y() != 0) {
            h = qBound(minimum, std::round(h * 40) / 40, MaxSize);
        }
    }
    if (aspect) {
        double factor = edges.x() != 0 ? w / p.width : h / p.height;
        factor = qBound(qMax(minimum / p.width, minimum / p.height), factor,
                        qMin(4 / p.width, 4 / p.height));
        w = p.width * factor;
        h = p.height * factor;
    }
    const double dx = edges.x() * (w - p.width) / 2;
    const double dy = edges.y() * (h - p.height) / 2;
    p.x += dx * std::cos(angle) - dy * std::sin(angle) - (w - p.width) / 2;
    p.y += dx * std::sin(angle) + dy * std::cos(angle) - (h - p.height) / 2;
    p.width = w;
    p.height = h;
    const auto before = map(original, {0.5, 0.5});
    const auto after = map(p, {0.5, 0.5});
    double fraction = 1;
    for (const auto &axis : {QPointF(before.x(), after.x()), QPointF(before.y(), after.y())}) {
        const double deltaCenter = axis.y() - axis.x();
        if (axis.y() < low && deltaCenter < 0) {
            fraction = qMin(fraction, (low - axis.x()) / deltaCenter);
        } else if (axis.y() > high && deltaCenter > 0) {
            fraction = qMin(fraction, (high - axis.x()) / deltaCenter);
        }
    }
    p.x = original.x + (p.x - original.x) * fraction;
    p.y = original.y + (p.y - original.y) * fraction;
    p.width = original.width + (p.width - original.width) * fraction;
    p.height = original.height + (p.height - original.height) * fraction;
    return constrained(p, false, zone);
}

Placement Layout::scale(Placement p, double factor, bool zone)
{
    const double minimum = zone ? MinZoneSize : MinDeviceSize;
    const auto center = map(p, {0.5, 0.5});
    p.width = qBound(minimum, p.width * factor, MaxSize);
    p.height = qBound(minimum, p.height * factor, MaxSize);
    p.x = center.x() - p.width / 2;
    p.y = center.y() - p.height / 2;
    return constrained(p, false, zone);
}

Placement Layout::rotate(Placement p, double degrees, bool snap)
{
    p.rotation += degrees;
    if (snap) {
        p.rotation = std::round(p.rotation / 15) * 15;
    }
    p.rotation = std::fmod(std::fmod(p.rotation, 360) + 360, 360);
    return p;
}
