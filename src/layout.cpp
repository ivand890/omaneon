#include "layout.h"
#include <QObject>
#include <cmath>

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
        if (!valid || p.x < 0 || p.x > 1 || p.y < 0 || p.y > 1
            || p.width <= 0 || p.width > 1 || p.height <= 0 || p.height > 1
            || p.x + p.width > 1 || p.y + p.height > 1) {
            *error = QObject::tr("Invalid placement: %1").arg(it.key());
            return false;
        }
        candidate.placements.insert(it.key(), p);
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
    for (const auto &device : devices) {
        ids.append(device.toObject().value("id").toString());
    }
    ids.removeDuplicates();
    ids.sort();
    const int count = qMax(1, ids.size());
    return {0, double(qMax(0, ids.indexOf(id))) / count, 1, 1.0 / count, 0};
}
