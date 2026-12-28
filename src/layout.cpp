#include "layout.h"
#include <QObject>
#include <cmath>
#include <QtMath>

namespace {
// Each LED shows the average of its grid cell. A cell much wider than this mixes most
// of an effect's colors into one washed-out tone.
constexpr double MaxAutomaticCellWidth = 0.125;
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

bool Layout::fromJson(const QJsonObject &json, Layout *out, QString *error)
{
    Layout candidate;
    for (auto it = json.begin(); it != json.end(); ++it) {
        const auto object = it.value().toObject();
        const QStringList fields{"x", "y", "width", "height", "rotation"};
        bool valid = !it.key().isEmpty() && it.value().isObject() && object.size() == fields.size();
        for (const auto &field : fields) {
            valid = valid && object.value(field).isDouble() && std::isfinite(object.value(field).toDouble());
        }
        Placement p{object.value("x").toDouble(), object.value("y").toDouble(),
                    object.value("width").toDouble(), object.value("height").toDouble(),
                    object.value("rotation").toDouble()};
        const double cx = p.x + p.width / 2;
        const double cy = p.y + p.height / 2;
        if (!valid || p.width < 0.02 || p.width > 4 || p.height < 0.02 || p.height > 4
            || cx < 0 || cx > 1 || cy < 0 || cy > 1) {
            *error = QObject::tr("Invalid placement: %1").arg(it.key());
            return false;
        }
        candidate.placements.insert(it.key(), rotate(p, 0, false));
    }
    *out = candidate;
    return true;
}

Placement Layout::placement(const QString &id, const QJsonArray &devices) const
{
    if (placements.contains(id)) {
        return placements.value(id);
    }
    QStringList ids;
    double width = 1;
    for (const auto &value : devices) {
        const auto device = value.toObject();
        ids.append(device.value("id").toString());
        const double columns = device.value("size").toArray().at(0).toDouble();
        if (ids.last() == id && columns > 0) {
            width = qMin(1.0, columns * MaxAutomaticCellWidth);
        }
    }
    ids.removeDuplicates();
    ids.sort();
    const int count = qMax(1, ids.size());
    return {(1 - width) / 2, double(qMax(0, ids.indexOf(id))) / count, width, 1.0 / count, 0};
}


QJsonObject Layout::json(const Placement &p)
{
    Layout layout;
    layout.placements.insert("p", p);
    return layout.toJson().value("p").toObject();
}

Placement Layout::constrained(Placement p, bool snap)
{
    p.width = qBound(0.02, p.width, 4.0);
    p.height = qBound(0.02, p.height, 4.0);
    if (snap) {
        p.x = std::round(p.x * 40) / 40;
        p.y = std::round(p.y * 40) / 40;
    }
    p.x = qBound(-p.width / 2, p.x, 1 - p.width / 2);
    p.y = qBound(-p.height / 2, p.y, 1 - p.height / 2);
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

QString Layout::hit(const QMap<QString, Placement> &placements, const QPointF &point)
{
    QString result;
    for (auto it = placements.begin(); it != placements.end(); ++it) {
        if (polygon(it.value()).containsPoint(point, Qt::OddEvenFill)) {
            result = it.key();
        }
    }
    return result;
}

Placement Layout::move(Placement p, QPointF delta, bool snap)
{
    p.x += delta.x();
    p.y += delta.y();
    return constrained(p, snap);
}

Placement Layout::resize(Placement p, QPointF edges, QPointF delta, bool aspect, bool snap)
{
    const Placement original = p;
    const double angle = qDegreesToRadians(p.rotation);
    const QPointF local(delta.x() * std::cos(angle) + delta.y() * std::sin(angle),
                        -delta.x() * std::sin(angle) + delta.y() * std::cos(angle));
    double w = qBound(0.02, p.width + edges.x() * local.x(), 4.0);
    double h = qBound(0.02, p.height + edges.y() * local.y(), 4.0);
    if (snap) {
        w = qBound(0.02, std::round(w * 40) / 40, 4.0);
        h = qBound(0.02, std::round(h * 40) / 40, 4.0);
    }
    if (aspect) {
        double factor = edges.x() != 0 ? w / p.width : h / p.height;
        factor = qBound(qMax(0.02 / p.width, 0.02 / p.height), factor,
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
        if (axis.y() < 0 && deltaCenter < 0) {
            fraction = qMin(fraction, -axis.x() / deltaCenter);
        } else if (axis.y() > 1 && deltaCenter > 0) {
            fraction = qMin(fraction, (1 - axis.x()) / deltaCenter);
        }
    }
    p.x = original.x + (p.x - original.x) * fraction;
    p.y = original.y + (p.y - original.y) * fraction;
    p.width = original.width + (p.width - original.width) * fraction;
    p.height = original.height + (p.height - original.height) * fraction;
    return constrained(p);
}

Placement Layout::scale(Placement p, double factor)
{
    const auto center = map(p, {0.5, 0.5});
    p.width = qBound(0.02, p.width * factor, 4.0);
    p.height = qBound(0.02, p.height * factor, 4.0);
    p.x = center.x() - p.width / 2;
    p.y = center.y() - p.height / 2;
    return constrained(p);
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
