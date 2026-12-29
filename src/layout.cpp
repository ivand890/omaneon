#include "layout.h"
#include "profiles.h"
#include <QRegularExpression>
#include <QObject>
#include <algorithm>
#include <cmath>
#include <utility>
#include <set>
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

bool targetsFromJson(const QJsonValue &value, QList<Layout::Target> *out, int limit,
                     const Layout::Filter &known)
{
    const auto array = value.toArray();
    out->clear();
    std::set<Layout::Target> seen;
    for (const auto &entry : array) {
        Layout::Target target;
        if (out->size() >= limit || !Layout::targetFromJson(entry, &target)
            || seen.count(target) || !known(target)) {
            continue;
        }
        seen.insert(target);
        out->append(target);
    }
    return (value.isUndefined() || value.isArray()) && out->size() == array.size();
}

Layout::Filter rememberedFilter(const Layout &layout, const QJsonObject &state)
{
    const auto names = state.value("names").toObject();
    const auto zoneNames = state.value("zoneNames").toObject();
    return [&layout, names, zoneNames](const Layout::Target &target) {
        const auto &id = target.device;
        const auto saved = layout.zones.value(id);
        if (target.zone.isEmpty()) {
            return !saved.split && (names.value(id).isString() || layout.placements.contains(id)
                                    || layout.zones.contains(id));
        }
        return saved.split && (saved.placements.contains(target.zone)
            || zoneNames.value(id).toObject().value(target.zone).isString());
    };
}
}

QJsonObject Layout::targetToJson(const Target &target)
{
    QJsonObject object{{"id", target.device}};
    if (!target.zone.isEmpty()) {
        object.insert("zone", target.zone);
    }
    return object;
}

bool Layout::targetFromJson(const QJsonValue &value, Target *out)
{
    if (!value.isObject()) {
        return false;
    }
    const auto object = value.toObject();
    const auto idValue = object.value("id");
    if (!idValue.isString() || idValue.toString().isEmpty()) {
        return false;
    }
    QString zone;
    if (object.contains("zone")) {
        const auto zoneValue = object.value("zone");
        if (!zoneValue.isString() || zoneValue.toString().isEmpty()) {
            return false;
        }
        zone = zoneValue.toString();
    }
    if (object.size() != (zone.isEmpty() ? 1 : 2)) {
        return false;
    }
    *out = {idValue.toString(), zone};
    return true;
}

QJsonObject Layout::groupsToJson(const Groups &groups)
{
    QJsonObject result;
    for (auto it = groups.begin(); it != groups.end(); ++it) {
        QJsonArray members;
        for (const auto &target : it->members) {
            members.append(targetToJson(target));
        }
        QJsonObject entry{{"name", it->name}, {"members", members}};
        if (it->rotation != 0) {
            entry.insert("rotation", it->rotation);
        }
        result.insert(it.key(), entry);
    }
    return result;
}

bool Layout::groupsFromJson(const QJsonValue &value, Groups *out, const Filter &known)
{
    static const QRegularExpression id(QRegularExpression::anchoredPattern("[0-9a-f]{32}"));
    const auto object = value.toObject();
    out->clear();
    std::set<Target> used;
    for (auto it = object.begin(); it != object.end(); ++it) {
        const auto entry = it.value().toObject();
        const auto rotation = entry.value("rotation");
        Group group{entry.value("name").toString(), {}};
        const auto members = entry.value("members").toArray();
        if (out->size() >= MaxGroups || !id.match(it.key()).hasMatch()
            || entry.size() != (rotation.isUndefined() ? 2 : 3)
            || (!rotation.isUndefined() && (!rotation.isDouble() || !std::isfinite(rotation.toDouble())))
            || !Profiles::validName(group.name) || group.name != group.name.trimmed()
            || members.size() < 2 || members.size() > MaxGroupSize
            || qsizetype(used.size()) + members.size() > MaxMembers) {
            continue;
        }
        group.rotation = rotate({}, rotation.toDouble(), false).rotation;
        for (const auto &v : members) {
            Target target;
            if (!targetFromJson(v, &target) || used.count(target)
                || group.members.contains(target) || !known(target)) {
                break;
            }
            group.members.append(target);
        }
        if (group.members.size() == members.size()) {
            used.insert(group.members.cbegin(), group.members.cend());
            out->insert(it.key(), group);
        }
    }
    return (value.isUndefined() || value.isObject()) && out->size() == object.size();
}

bool Layout::loadGroups(const QJsonObject &state)
{
    return groupsFromJson(state.value("groups"), &groups, rememberedFilter(*this, state));
}

void Layout::removeMembers(Groups &groups, const Filter &remove)
{
    for (auto it = groups.begin(); it != groups.end();) {
        it->members.removeIf(remove);
        if (it->members.size() < 2) {
            it = groups.erase(it);
        } else {
            ++it;
        }
    }
}

QJsonArray Layout::orderToJson(const Order &order)
{
    QJsonArray result;
    for (const auto &target : order) {
        result.append(targetToJson(target));
    }
    return result;
}

bool Layout::orderFromJson(const QJsonValue &value, Order *out, const Filter &known)
{
    return targetsFromJson(value, out, MaxOrder, known);
}

void Layout::removeTargets(Order &order, const Filter &remove)
{
    order.removeIf(remove);
}

bool Layout::loadOrder(const QJsonObject &state)
{
    return orderFromJson(state.value("order"), &order, rememberedFilter(*this, state));
}

QJsonArray Layout::hiddenToJson(const Hidden &hidden)
{
    QJsonArray result;
    for (const auto &target : hidden) {
        result.append(targetToJson(target));
    }
    return result;
}

bool Layout::hiddenFromJson(const QJsonValue &value, Hidden *out, const Filter &known)
{
    QList<Target> parsed;
    const bool ok = targetsFromJson(value, &parsed, MaxHidden, known);
    out->clear();
    for (const auto &target : std::as_const(parsed)) {
        out->insert(target);
    }
    return ok;
}

void Layout::removeTargets(Hidden &hidden, const Filter &remove)
{
    for (auto it = hidden.begin(); it != hidden.end();) {
        it = remove(*it) ? hidden.erase(it) : std::next(it);
    }
}

bool Layout::loadHidden(const QJsonObject &state)
{
    return hiddenFromJson(state.value("hidden"), &hidden, rememberedFilter(*this, state));
}

bool Layout::overlaps(const Placement &a, const Placement &b)
{
    const auto pa = polygon(a);
    const auto pb = polygon(b);
    // Separating Axis Theorem on the two rotated rectangles; require positive
    // overlap depth so edge-touching split zones do not count as overlapping.
    const auto separated = [&](const QPointF &edge) {
        const double length = std::hypot(edge.x(), edge.y());
        if (length == 0) {
            return true;
        }
        const QPointF axis(-edge.y() / length, edge.x() / length);
        const auto range = [&](const QPolygonF &poly) {
            double lo = QPointF::dotProduct(poly[0], axis);
            double hi = lo;
            for (int i = 1; i < poly.size(); ++i) {
                const double value = QPointF::dotProduct(poly[i], axis);
                lo = qMin(lo, value);
                hi = qMax(hi, value);
            }
            return QPair<double, double>{lo, hi};
        };
        const auto ra = range(pa);
        const auto rb = range(pb);
        constexpr double Epsilon = 1e-9;
        return ra.second <= rb.first + Epsilon || rb.second <= ra.first + Epsilon;
    };
    return !separated(pa[1] - pa[0]) && !separated(pa[2] - pa[1])
        && !separated(pb[1] - pb[0]) && !separated(pb[2] - pb[1]);
}

Layout::Order Layout::stackingOrder(const Items &items, const Order &order, bool includeUnavailable)
{
    std::set<Target> ordered;
    QList<Target> tail;
    for (const auto &target : order) {
        if ((includeUnavailable || items.contains(target)) && ordered.insert(target).second) {
            tail.append(target);
        }
    }
    QList<Target> result;
    result.reserve(items.size());
    for (auto it = items.cbegin(); it != items.cend(); ++it) {
        if (!ordered.count(it.key())) {
            result.append(it.key());
        }
    }
    result.append(tail);
    return result;
}

Layout::Order Layout::mergeOrder(const Items &items, Order stack, const Order &next)
{
    // Only replace the slots of the items being reordered. The rest may be
    // unplugged or belong to devices added since a profile was saved.
    const std::set<Target> moving(next.cbegin(), next.cend());
    auto replacement = next.cbegin();
    for (auto &target : stack) {
        if (moving.count(target)) {
            target = *replacement++;
        }
    }
    if (stack.size() > MaxOrder) {
        // An ascending prefix is implicit. Keep unavailable targets explicit
        // so the next edit still knows where their slots are.
        qsizetype prefix = 0;
        while (prefix < stack.size() && items.contains(stack[prefix])
               && (prefix == 0 || stack[prefix - 1] < stack[prefix])) {
            ++prefix;
        }
        stack.remove(0, prefix);
    }
    return stack;
}

Layout::Order Layout::reorder(const Items &items, const Order &order,
                              const QList<Target> &selection, OrderAction action,
                              const Overlap &overlap, const Hidden &hidden)
{
    const auto intersects = [&](const Target &a, const Target &b) {
        return overlap ? overlap(a, b) : overlaps(items.value(a), items.value(b));
    };
    // Keep even implicit hidden slots in the full stack used by mergeOrder below.
    auto current = stackingOrder(items, order);
    current.removeIf([&](const Target &target) { return hidden.count(target); });
    std::set<Target> picked;
    for (const auto &target : selection) {
        if (items.contains(target) && !hidden.count(target)) {
            picked.insert(target);
        }
    }
    if (picked.empty() || picked.size() == size_t(current.size())) {
        return order;
    }
    QList<Target> selected;
    QList<Target> unselected;
    for (const auto &target : current) {
        if (picked.count(target)) {
            selected.append(target);
        } else {
            unselected.append(target);
        }
    }
    QList<Target> next;
    next.reserve(current.size());
    if (action == OrderAction::Front) {
        next = unselected;
        next.append(selected);
    } else if (action == OrderAction::Back) {
        next = selected;
        next.append(unselected);
    } else if (action == OrderAction::Forward) {
        int targetIndex = -1;
        for (int j = 0; j < current.size(); ++j) {
            if (picked.count(current[j])) {
                continue;
            }
            for (int k = 0; k < j; ++k) {
                if (picked.count(current[k]) && intersects(current[k], current[j])) {
                    targetIndex = j;
                    break;
                }
            }
            if (targetIndex >= 0) {
                break;
            }
        }
        if (targetIndex < 0) {
            return order;
        }
        // Gather at the topmost member, so no member drops below an item it covered.
        for (int i = current.size() - 1; i > targetIndex; --i) {
            if (picked.count(current[i])) {
                targetIndex = i;
            }
        }
        for (int i = 0; i <= targetIndex; ++i) {
            if (!picked.count(current[i])) {
                next.append(current[i]);
            }
        }
        next.append(selected);
        for (int i = targetIndex + 1; i < current.size(); ++i) {
            if (!picked.count(current[i])) {
                next.append(current[i]);
            }
        }
    } else if (action == OrderAction::Backward) {
        int targetIndex = -1;
        for (int j = current.size() - 1; j >= 0; --j) {
            if (picked.count(current[j])) {
                continue;
            }
            for (int k = j + 1; k < current.size(); ++k) {
                if (picked.count(current[k]) && intersects(current[k], current[j])) {
                    targetIndex = j;
                    break;
                }
            }
            if (targetIndex >= 0) {
                break;
            }
        }
        if (targetIndex < 0) {
            return order;
        }
        for (int i = 0; i < targetIndex; ++i) {
            if (picked.count(current[i])) {
                targetIndex = i;
            }
        }
        for (int i = 0; i < targetIndex; ++i) {
            if (!picked.count(current[i])) {
                next.append(current[i]);
            }
        }
        next.append(selected);
        for (int i = targetIndex; i < current.size(); ++i) {
            if (!picked.count(current[i])) {
                next.append(current[i]);
            }
        }
    }
    if (next == current) {
        return order;
    }
    const auto result = mergeOrder(items, stackingOrder(items, order, true), next);
    return result.size() <= MaxOrder ? result : order;
}

Placement Layout::bounds(const Items &items, double rotation, const Filter &isRing)
{
    // Measure in the group's axes, then put only the center back in canvas space.
    const double angle = qDegreesToRadians(rotation);
    const double c = std::cos(angle), s = std::sin(angle);
    QRectF box;
    for (auto it = items.begin(); it != items.end(); ++it) {
        auto p = it.value();
        if (rotation != 0) {
            const auto center = map(p, {.5, .5});
            p.x = c * center.x() + s * center.y() - p.width / 2;
            p.y = c * center.y() - s * center.x() - p.height / 2;
            p.rotation -= rotation;
        }
        // A ring's angle locates LED 0. Its round box travels with the center.
        if (isRing && isRing(it.key())) {
            p.rotation = 0;
        }
        box |= polygon(p).boundingRect();
    }
    if (rotation != 0) {
        const auto center = box.center();
        box.moveCenter({c * center.x() - s * center.y(), s * center.x() + c * center.y()});
    }
    return {box.x(), box.y(), box.width(), box.height(), rotation};
}

Layout::Items Layout::moveItems(Items items, QPointF delta, bool snap, const Placement *referenceBox)
{
    if (snap) {
        const auto box = referenceBox ? *referenceBox : bounds(items);
        delta = {std::round((box.x + delta.x()) * 40) / 40 - box.x,
                 std::round((box.y + delta.y()) * 40) / 40 - box.y};
    }
    for (auto it = items.cbegin(); it != items.cend(); ++it) {
        const bool zone = !it.key().zone.isEmpty();
        const double low = zone ? MinZoneCenter : 0;
        const double high = zone ? MaxZoneCenter : 1;
        const auto c = map(it.value(), {.5, .5});
        delta = {qBound(low - c.x(), delta.x(), high - c.x()),
                 qBound(low - c.y(), delta.y(), high - c.y())};
    }
    for (auto it = items.begin(); it != items.end(); ++it) {
        it.value() = move(it.value(), delta, false, !it.key().zone.isEmpty());
    }
    return items;
}

Layout::Items Layout::resizeItems(const Items &items, QPointF edges, QPointF delta, bool snap,
                                  const Placement *referenceBox)
{
    const auto box = referenceBox ? *referenceBox : bounds(items);
    const auto anchor = map(box, {.5 - edges.x() / 2, .5 - edges.y() / 2});
    const auto diagonal = (map(box, {.5, .5}) - anchor) * 2;
    const auto lengthSquared = QPointF::dotProduct(diagonal, diagonal);
    if (lengthSquared == 0) {
        return items;
    }
    double factor = 1 + QPointF::dotProduct(delta, diagonal) / lengthSquared;
    if (snap) {
        const double units = qMax(box.width, box.height) * 40;
        factor = std::round(factor * units) / units;
    }
    return scaleItems(items, factor, anchor);
}

Layout::Items Layout::scaleItems(Items items, double factor, QPointF anchor)
{
    // Both dimensions and both center coordinates are linear in the same factor.
    for (auto it = items.cbegin(); it != items.cend(); ++it) {
        const bool zone = !it.key().zone.isEmpty();
        const double minimum = zone ? MinZoneSize : MinDeviceSize;
        const double low = zone ? MinZoneCenter : 0;
        const double high = zone ? MaxZoneCenter : 1;
        factor = qBound(minimum / qMin(it->width, it->height), factor,
                        MaxSize / qMax(it->width, it->height));
        const auto c = map(it.value(), {.5, .5});
        const auto limit = [&](double origin, double distance) {
            if (distance != 0) {
                const double a = (low - origin) / distance;
                const double b = (high - origin) / distance;
                factor = qBound(qMin(a, b), factor, qMax(a, b));
            }
        };
        limit(anchor.x(), c.x() - anchor.x());
        limit(anchor.y(), c.y() - anchor.y());
    }
    if (factor != 1) {
        for (auto it = items.begin(); it != items.end(); ++it) {
            auto &p = it.value();
            p.x = anchor.x() + (p.x - anchor.x()) * factor;
            p.y = anchor.y() + (p.y - anchor.y()) * factor;
            p.width *= factor;
            p.height *= factor;
            p = constrained(p, false, !it.key().zone.isEmpty());
        }
    }
    return items;
}

Layout::Items Layout::rotateItems(Items items, double degrees, bool snap,
                                  const QPointF *customPivot, double *applied)
{
    const auto pivot = customPivot ? *customPivot : map(bounds(items), {.5, .5});
    if (snap) {
        degrees = std::round(degrees / 15) * 15;
    }
    const double sign = degrees < 0 ? -1 : 1;
    double angle = qDegreesToRadians(std::abs(degrees));
    for (auto it = items.cbegin(); it != items.cend(); ++it) {
        const bool zone = !it.key().zone.isEmpty();
        const double low = zone ? MinZoneCenter : 0;
        const double high = zone ? MaxZoneCenter : 1;
        const auto d = map(it.value(), {.5, .5}) - pivot;
        const double radius = std::hypot(d.x(), d.y());
        // Find the first outward crossing, even if a long arc ends back inside.
        // Each half-plane requires a*cos(t) + b*sin(t) <= limit.
        const auto limitAngle = [&](double a, double b, double limit) {
            if (radius <= limit || radius == 0) {
                return;
            }
            double crossing = std::atan2(b, a) - std::acos(qBound(-1., limit / radius, 1.));
            if (crossing < -1e-12) {
                crossing += 2 * M_PI;
            }
            angle = qMin(angle, qMax(0., crossing));
        };
        limitAngle(d.x(), -sign * d.y(), high - pivot.x());
        limitAngle(-d.x(), sign * d.y(), pivot.x() - low);
        limitAngle(d.y(), sign * d.x(), high - pivot.y());
        limitAngle(-d.y(), -sign * d.x(), pivot.y() - low);
    }
    if (applied) {
        *applied = sign * qRadiansToDegrees(angle);
    }
    if (angle == 0) {
        return items;
    }
    angle *= sign;
    for (auto it = items.begin(); it != items.end(); ++it) {
        auto &p = it.value();
        const auto d = map(p, {.5, .5}) - pivot;
        p.x = pivot.x() + d.x() * std::cos(angle) - d.y() * std::sin(angle) - p.width / 2;
        p.y = pivot.y() + d.x() * std::sin(angle) + d.y() * std::cos(angle) - p.height / 2;
        p.rotation += qRadiansToDegrees(angle);
        p = constrained(p, false, !it.key().zone.isEmpty());
    }
    return items;
}

namespace {
struct ArrangeObject {
    Layout::Order members;
    QRectF box;
    QString controller;
    int band = 0;
    bool selected = false;
    bool active = false;
};

QList<ArrangeObject> arrangeObjects(const Layout::Items &items, const Layout::Groups &groups,
                                   const Layout::Order &participants, const Layout::Order &selection,
                                   const Layout::Filter &isRing)
{
    const std::set<Layout::Target> visible(participants.begin(), participants.end());
    const std::set<Layout::Target> selected(selection.begin(), selection.end());
    std::set<Layout::Target> grouped;
    QList<ArrangeObject> objects;
    const auto add = [&](const Layout::Order &members) {
        ArrangeObject object;
        for (const auto &target : members) {
            if (!items.contains(target)) {
                continue;
            }
            object.active |= visible.count(target) != 0;
            object.selected |= selected.count(target) != 0;
            object.members.append(target);
            auto p = items.value(target);
            if (isRing && isRing(target)) {
                p.rotation = 0;
            }
            object.box |= Layout::polygon(p).boundingRect();
        }
        if (object.active || object.selected) {
            if (members.size() == 1 && !members.first().zone.isEmpty()) {
                object.controller = members.first().device;
            }
            objects.append(object);
        }
    };
    for (const auto &group : groups) {
        grouped.insert(group.members.begin(), group.members.end());
        add(group.members);
    }
    for (auto it = items.cbegin(); it != items.cend(); ++it) {
        if (!grouped.count(it.key()) && (visible.count(it.key()) || selected.count(it.key()))) {
            add({it.key()});
        }
    }
    return objects;
}

void readingOrder(QList<ArrangeObject> &objects)
{
    std::stable_sort(objects.begin(), objects.end(), [](const auto &a, const auto &b) {
        return a.box.center().y() < b.box.center().y();
    });
    // Every object in a packed row contains its centerline, even after a JSON round trip.
    for (int first = 0; first < objects.size();) {
        const double y = objects[first].box.center().y();
        int end = first;
        while (end < objects.size() && objects[end].box.top() <= y) {
            objects[end++].band = first;
        }
        std::stable_sort(objects.begin() + first, objects.begin() + end, [](const auto &a, const auto &b) {
            return a.box.center().x() < b.box.center().x();
        });
        first = end;
    }

    // Gather a controller's ungrouped zones at its first occurrence in reading order.
    QMap<QString, QList<ArrangeObject>> zones;
    for (const auto &object : std::as_const(objects)) {
        if (!object.controller.isEmpty()) {
            zones[object.controller].append(object);
        }
    }
    QList<ArrangeObject> ordered;
    for (const auto &object : std::as_const(objects)) {
        if (object.controller.isEmpty()) {
            ordered.append(object);
        } else {
            ordered.append(zones.take(object.controller));
        }
    }
    // Keep row boundaries in place when a zone moves past unrelated objects.
    for (int i = 0; i < ordered.size(); ++i) {
        ordered[i].band = objects[i].band;
    }
    objects = ordered;
}

struct Row {
    int first = 0;
    double width = 0;
    double height = 0;
    double totalHeight = 0;
    double cost = 0;
};

constexpr double FitExtent = 1 + 1e-12;

bool sameController(const ArrangeObject &a, const ArrangeObject &b)
{
    return !a.controller.isEmpty() && a.controller == b.controller;
}

// For each prefix keep the shortest stack of rows that fits. Checking possible
// last rows avoids unnecessary shrinking when a greedy wrap separates tall items.
QList<Row> packRows(const QList<ArrangeObject> &objects, double scale, QPointF gap, bool keepBands,
                    bool keepZones = false, double extent = FitExtent)
{
    QList<Row> rows(objects.size() + 1);
    // An oversized controller must wrap, but other controllers may still fit intact.
    if (keepZones) {
        for (int first = 0; first < objects.size();) {
            int end = first + 1;
            double width = objects[first].box.width() * scale;
            while (end < objects.size() && sameController(objects[first], objects[end])) {
                width += objects[end++].box.width() * scale + gap.x();
            }
            if (width <= extent) {
                for (int i = first + 1; i < end; ++i) {
                    rows[i].totalHeight = 2;
                }
            }
            first = end;
        }
    }
    for (int end = 1; end <= objects.size(); ++end) {
        Row &best = rows[end];
        if (best.totalHeight > extent) {
            continue;
        }
        best.totalHeight = 2;
        double width = 0;
        double height = 0;
        for (int i = end - 1; i >= 0; --i) {
            if (keepBands && objects[i].band != objects[end - 1].band) {
                break;
            }
            width += objects[i].box.width() * scale + (i == end - 1 ? 0 : gap.x());
            if (width > extent) {
                break;
            }
            height = qMax(height, objects[i].box.height() * scale);
            const double total = rows[i].totalHeight + height + (i ? gap.y() : 0);
            // Prefer even row widths among equally tall arrangements.
            const double cost = rows[i].cost + width * width;
            if (total < best.totalHeight || (total == best.totalHeight && cost < best.cost)) {
                best = {i, width, height, total, cost};
            }
        }
        if (best.totalHeight > extent) {
            return {};
        }
    }
    return rows;
}

// Only relax reading order when even the smallest ordered layout cannot fit.
// Leave controller runs intact so readingOrder will recover the new order.
QList<ArrangeObject> fillRows(QList<ArrangeObject> objects, double scale, QPointF gap)
{
    // Pull at most one later object across each break. The ordered packer
    // can then choose the best breaks without disturbing the rest of the row.
    double top = 0;
    for (int first = 0; first < objects.size();) {
        int end = first + 1;
        double width = objects[first].box.width() * scale;
        const auto fits = [&](int j) {
            return width + gap.x() + objects[j].box.width() * scale <= FitExtent;
        };
        while (end < objects.size() && fits(end)) {
            width += gap.x() + objects[end++].box.width() * scale;
        }
        if (end < objects.size() && !sameController(objects[end - 1], objects[end])) {
            for (int j = end + 1; j < objects.size(); ++j) {
                if (fits(j) && !sameController(objects[j - 1], objects[j])
                    && (j + 1 == objects.size() || !sameController(objects[j], objects[j + 1]))) {
                    objects.move(j, end++);
                    break;
                }
            }
        }
        for (int i = first; i < end; ++i) {
            objects[i].band = first;
        }
        first = end;
        // Gaps alone bound the number of lookaheads even for thousands of tiny zones.
        top += gap.y();
        if (top >= 1) {
            break;
        }
    }
    return objects;
}

bool outlinesFit(const Placement &a, const Placement &b, double gap)
{
    const QRectF canvas(0, 0, 1, 1);
    auto pa = Layout::polygon(a);
    auto pb = Layout::polygon(b);
    if (!canvas.contains(pa.boundingRect()) || !canvas.contains(pb.boundingRect())
        || Layout::overlaps(a, b)) {
        return false;
    }
    // For disjoint polygons the minimum distance runs from a vertex to an
    // edge. Measure in pixels since rotation takes place in normalized space.
    for (auto *polygon : {&pa, &pb}) {
        for (auto &p : *polygon) {
            p = {320 * p.x(), 200 * p.y()};
        }
    }
    const auto clear = [gap](const QPolygonF &points, const QPolygonF &edges) {
        for (const auto &p : points) {
            for (int i = 0; i < edges.size(); ++i) {
                const auto v = edges[(i + 1) % edges.size()] - edges[i];
                const auto d = p - edges[i];
                const double t = qBound(0., QPointF::dotProduct(d, v) / QPointF::dotProduct(v, v), 1.);
                const auto delta = d - t * v;
                if (QPointF::dotProduct(delta, delta) < gap * gap) {
                    return false;
                }
            }
        }
        return true;
    };
    return clear(pa, pb) && clear(pb, pa);
}

// Two long rotated strips can share most of their bounding boxes. Limit the
// search to pairs of independent rectangles and a fixed set of translations.
Layout::Items packOutlines(const QList<ArrangeObject> &objects, const Layout::Items &items,
                           const Layout::Filter &isRing, QPointF center)
{
    if (objects.size() != 2 || objects[0].members.size() != 1 || objects[1].members.size() != 1) {
        return items;
    }
    const auto &a = objects[0].members.first();
    const auto &b = objects[1].members.first();
    auto p = items.value(a);
    auto q = items.value(b);
    if ((isRing && (isRing(a) || isRing(b))) || outlinesFit(p, q, 2)) {
        return items;
    }
    const auto size = objects[0].box.size().expandedTo(objects[1].box.size());
    if (size.width() > 1 || size.height() > 1) {
        return items;
    }
    for (double gap : {10., 2.}) {
        for (int step = 1; step <= 32; ++step) {
            const double fraction = step / 64.;
            for (const auto &d : {QPointF((1 - size.width()) * fraction, 0),
                                  QPointF(0, (1 - size.height()) * fraction)}) {
                const auto margin = QPointF(size.width(), size.height()) / 2 + d;
                const double x = qBound(margin.x(), center.x(), 1 - margin.x());
                const double y = qBound(margin.y(), center.y(), 1 - margin.y());
                p.x = x - d.x() - p.width / 2;
                p.y = y - d.y() - p.height / 2;
                q.x = x + d.x() - q.width / 2;
                q.y = y + d.y() - q.height / 2;
                if (outlinesFit(p, q, gap)) {
                    auto result = items;
                    result[a] = p;
                    result[b] = q;
                    return result;
                }
            }
        }
    }
    return items;
}
}

Layout::Items Layout::arrange(const Items &items, const Groups &groups, const Order &participants,
                              const Order &selection, const Filter &isRing)
{
    auto objects = arrangeObjects(items, groups, participants, selection, isRing);
    // Hidden selections still determine scope. Only active objects take up space.
    const auto selected = [](const ArrangeObject &o) { return o.selected; };
    const bool local = std::count_if(objects.cbegin(), objects.cend(), selected) >= 2;
    objects.removeIf([local](const ArrangeObject &o) { return !o.active || (local && !o.selected); });
    if (objects.isEmpty()) {
        return items;
    }
    readingOrder(objects);

    QRectF bounds;
    double minimum = 0;
    for (const auto &object : std::as_const(objects)) {
        bounds |= object.box;
        for (const auto &target : object.members) {
            const auto p = items.value(target);
            const double limit = target.zone.isEmpty() ? MinDeviceSize : MinZoneSize;
            minimum = qMax(minimum, limit / qMin(p.width, p.height));
        }
    }

    double scale = 1;
    const auto center = local ? bounds.center() : QPointF(.5, .5);
    const QPointF preferred(10. / 320, 10. / 200);
    QPointF gap;
    // Recheck both gaps for each new order, just as the next Arrange will.
    const auto atMinimum = [&](const QList<ArrangeObject> &order) {
        gap = preferred;
        auto rows = packRows(order, minimum, gap, false);
        if (rows.isEmpty()) {
            gap /= 5;
            rows = packRows(order, minimum, gap, false);
        }
        return rows;
    };
    auto smallest = atMinimum(objects);
    if (smallest.isEmpty() && objects.size() > 2) {
        for (const auto &spacing : {preferred, preferred / 5}) {
            auto filled = fillRows(objects, minimum, spacing);
            smallest = atMinimum(filled);
            if (!smallest.isEmpty()) {
                objects = filled;
                break;
            }
        }
    }
    if (smallest.isEmpty()) {
        return packOutlines(objects, items, isRing, center);
    }

    const bool zones = std::adjacent_find(objects.cbegin(), objects.cend(), sameController) != objects.cend();
    const auto fullSize = [&](bool keepZones) {
        auto rows = packRows(objects, 1, gap, true, keepZones);
        return rows.isEmpty() ? packRows(objects, 1, gap, false, keepZones) : rows;
    };
    auto rows = fullSize(zones);
    if (rows.isEmpty() && zones) {
        rows = fullSize(false);
    }
    if (rows.isEmpty()) {
        scale = minimum;
        rows = smallest;
        double high = 1;
        for (int i = 0; i < 40; ++i) {
            const double mid = (scale + high) / 2;
            // Keep the roundoff allowance in reserve for the next full-size check.
            auto trial = packRows(objects, mid, gap, false, false, 1);
            if (trial.isEmpty()) {
                high = mid;
            } else {
                rows = trial;
                scale = mid;
            }
        }
        if (zones) {
            const auto together = packRows(objects, scale, gap, false, true);
            if (!together.isEmpty()) {
                rows = together;
            }
        }
    }

    double width = 0;
    for (int end = objects.size(); end > 0; end = rows[end].first) {
        width = qMax(width, rows[end].width);
    }
    const double height = rows.last().totalHeight;
    const double cx = width >= 1 ? .5 : qBound(width / 2, center.x(), 1 - width / 2);
    const double top = height >= 1 ? 0 : qBound(0., center.y() - height / 2, 1 - height);
    Items result = items;
    for (int end = objects.size(); end > 0; end = rows[end].first) {
        const auto &row = rows[end];
        double x = cx - row.width / 2;
        const double y = top + row.totalHeight - row.height / 2;
        for (int i = row.first; i < end; ++i) {
            const auto &object = objects[i];
            const auto delta = QPointF(x, y) - QPointF(object.box.left(), object.box.center().y()) * scale;
            for (const auto &target : object.members) {
                const auto p = items.value(target);
                const auto pos = QPointF(p.x, p.y) * scale + delta;
                // Retain exact stored values (including automatic placements) for roundoff-only moves.
                if (scale != 1 || std::abs(pos.x() - p.x) > 1e-10 || std::abs(pos.y() - p.y) > 1e-10) {
                    const double limit = target.zone.isEmpty() ? MinDeviceSize : MinZoneSize;
                    result[target] = {pos.x(), pos.y(), qMax(limit, p.width * scale),
                                      qMax(limit, p.height * scale), p.rotation};
                }
            }
            x += object.box.width() * scale + gap.x();
        }
    }
    return result;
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
    for (const auto key : {"automatic", "name", "connected", "zoneLayout", "zoneNames",
                           "customZoneNames", "shape", "zoneShapes"}) {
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
    const auto position = [&](double x, double half) {
        const double result = qBound(low - half, x, high - half);
        // Reconstructing a center at -3 can round one ulp outside the wire limits.
        return result + half < low ? std::nextafter(result, high) : result;
    };
    p.x = position(p.x, p.width / 2);
    p.y = position(p.y, p.height / 2);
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
