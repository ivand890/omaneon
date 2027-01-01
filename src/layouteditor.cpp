#include "layouteditor.h"
#include "profiles.h"
#include <QAbstractListModel>
#include <QUuid>
#include <QCoreApplication>
#include <QFontMetricsF>
#include <QHoverEvent>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QQmlEngine>
#include <QtMath>
#include <cmath>
#include <utility>

static void registerLayoutEditor()
{
    qmlRegisterType<LayoutEditor>("Omaneon", 1, 0, "LayoutEditor");
}
Q_COREAPP_STARTUP_FUNCTION(registerLayoutEditor)

class LayoutEditor::RowModel : public QAbstractListModel
{
public:
    enum Roles { RowRole = Qt::UserRole + 1 };

    explicit RowModel(QObject *parent = nullptr) : QAbstractListModel(parent) {}

    int rowCount(const QModelIndex &parent = QModelIndex()) const override
    {
        return parent.isValid() ? 0 : int(m_rows.size());
    }

    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= int(m_rows.size())) {
            return {};
        }
        return role == RowRole ? m_rows.at(index.row()) : QVariant{};
    }

    QHash<int, QByteArray> roleNames() const override
    {
        return {{RowRole, "row"}};
    }

    // Preserve delegate identity across refreshes, fold/unfold, and reorders so focus and scroll stay intact.
    void sync(const QVariantList &next)
    {
        if (next == m_rows) {
            return;
        }
        const int nextSize = int(next.size());
        QHash<QString, int> nextOrder;
        nextOrder.reserve(nextSize);
        for (int i = 0; i < nextSize; ++i) {
            nextOrder.insert(rowKey(next.at(i)), i);
        }
        if (nextOrder.size() != nextSize) {
            beginResetModel();
            m_rows = next;
            endResetModel();
            return;
        }

        for (int i = int(m_rows.size()) - 1; i >= 0; --i) {
            if (nextOrder.contains(rowKey(m_rows.at(i)))) {
                continue;
            }
            int first = i;
            while (first > 0 && !nextOrder.contains(rowKey(m_rows.at(first - 1)))) {
                --first;
            }
            beginRemoveRows({}, first, i);
            m_rows.erase(m_rows.begin() + first, m_rows.begin() + i + 1);
            endRemoveRows();
            i = first;
        }

        const int surviving = int(m_rows.size());
        if (surviving > 1) {
            QList<int> order(surviving);
            bool ordered = true;
            for (int i = 0; i < surviving; ++i) {
                order[i] = nextOrder.value(rowKey(m_rows.at(i)));
                if (i > 0 && order[i] <= order[i - 1]) {
                    ordered = false;
                }
            }
            if (!ordered) {
                // Keep the longest increasing subsequence stationary to minimize moves.
                QList<int> tails;
                QList<int> tailIdx;
                QList<int> prev(surviving, -1);
                for (int i = 0; i < surviving; ++i) {
                    const auto it = std::lower_bound(tails.begin(), tails.end(), order[i]);
                    const int pos = int(it - tails.begin());
                    if (it == tails.end()) {
                        tails.append(order[i]);
                        tailIdx.append(i);
                    } else {
                        *it = order[i];
                        tailIdx[pos] = i;
                    }
                    if (pos > 0) {
                        prev[i] = tailIdx[pos - 1];
                    }
                }
                QSet<QString> placed;
                for (int idx = tailIdx.last(); idx >= 0; idx = prev[idx]) {
                    placed.insert(rowKey(m_rows.at(idx)));
                }
                QList<QString> toMove;
                for (int i = 0; i < surviving; ++i) {
                    const auto key = rowKey(m_rows.at(i));
                    if (!placed.contains(key)) {
                        toMove.append(key);
                    }
                }
                for (const auto &key : std::as_const(toMove)) {
                    const int targetOrder = nextOrder.value(key);
                    int from = -1;
                    int pos = int(m_rows.size());
                    for (int i = 0; i < int(m_rows.size()); ++i) {
                        const auto curKey = rowKey(m_rows.at(i));
                        if (curKey == key) {
                            from = i;
                        } else if (pos == int(m_rows.size()) && placed.contains(curKey)
                                   && nextOrder.value(curKey) > targetOrder) {
                            pos = i;
                        }
                    }
                    if (from >= 0) {
                        if (from < pos - 1) {
                            beginMoveRows({}, from, from, {}, pos);
                            m_rows.move(from, pos - 1);
                            endMoveRows();
                        } else if (from > pos) {
                            beginMoveRows({}, from, from, {}, pos);
                            m_rows.move(from, pos);
                            endMoveRows();
                        }
                        placed.insert(key);
                    }
                }
            }
        }

        int i = 0;
        while (i < nextSize) {
            if (i < int(m_rows.size()) && rowKey(m_rows.at(i)) == rowKey(next.at(i))) {
                if (m_rows.at(i) != next.at(i)) {
                    m_rows[i] = next.at(i);
                    const auto idx = index(i);
                    emit dataChanged(idx, idx, {RowRole});
                }
                ++i;
                continue;
            }
            int end = i;
            while (end < nextSize
                   && (i >= int(m_rows.size()) || rowKey(m_rows.at(i)) != rowKey(next.at(end)))) {
                ++end;
            }
            beginInsertRows({}, i, end - 1);
            for (int j = i; j < end; ++j) {
                m_rows.insert(j, next.at(j));
            }
            endInsertRows();
            i = end;
        }
    }

private:
    static QString rowKey(const QVariant &value)
    {
        return value.toMap().value("rowKey").toString();
    }

    QVariantList m_rows;
};

LayoutEditor::LayoutEditor(QQuickItem *parent) : QQuickPaintedItem(parent), m_rowModel(new RowModel(this))
{
    const auto cancel = [this] {
        if (!isVisible() || !isEnabled()) {
            mouseUngrabEvent();
            updateHover({-1, -1});
        }
    };
    connect(this, &QQuickItem::visibleChanged, this, cancel);
    connect(this, &QQuickItem::enabledChanged, this, cancel);
    connect(this, &QQuickItem::widthChanged, this, &LayoutEditor::viewChanged);
    connect(this, &QQuickItem::heightChanged, this, &LayoutEditor::viewChanged);
    connect(this, &LayoutEditor::viewChanged, this, [this] {
        m_clicked = {};
        updateHover(m_pointer);
        update();
    });
    setAcceptedMouseButtons(Qt::LeftButton | Qt::MiddleButton | Qt::RightButton);
    setAcceptHoverEvents(true);
    setAntialiasing(true);
    connect(this, &LayoutEditor::changed, this, [this] { update(); });
}

void LayoutEditor::setClient(DaemonClient *client)
{
    if (m_client != client) {
        m_expanded.clear();
    }
    if (m_client) {
        mouseUngrabEvent();
        disconnect(m_client, nullptr, this, nullptr);
    }
    m_client = client;
    if (client) {
        m_image = client->previewImage();
        connect(client, &DaemonClient::changed, this, &LayoutEditor::clientChanged);
        connect(client, &DaemonClient::previewChanged, this, [this] {
            m_image = m_client->previewImage();
            update();
        });
    } else {
        m_image = QImage();
    }
    clientChanged();
    // The new client's image needs painting even if its layout is the same.
    emit changed();
}

QVariantMap LayoutEditor::placement() const
{
    if (!selectedGroup().isEmpty()) {
        return m_placements.contains(m_selected) ? Layout::json(selectionBox()).toVariantMap() : QVariantMap{};
    }
    const auto entry = m_entries.value(selected()).toMap();
    if (selectedZone().isEmpty()) {
        return entry;
    }
    if (!m_placements.contains(m_selected)) {
        return {};
    }
    auto result = Layout::json(current()).toVariantMap();
    result.insert("connected", entry.value("connected"));
    result.insert("automatic", !entry.value("zoneLayout").toMap().value("placements")
                  .toMap().contains(selectedZone()));
    return result;
}

bool LayoutEditor::split() const
{
    return m_entries.value(selected()).toMap().value("zoneLayout").toMap().value("split").toBool();
}

Shape LayoutEditor::shapeFor(const Target &target) const
{
    return m_shapes.value(target);
}

bool LayoutEditor::isRing(const Target &target) const
{
    return m_shapes.value(target).kind == Shape::Kind::Ring;
}

bool LayoutEditor::isSingleRing() const
{
    return selectionCount() == 1 && isRing(m_selected);
}

bool LayoutEditor::canShapeTarget(const Target &target) const
{
    if (!m_placements.contains(target) && !m_inactive.contains(target)) {
        return false;
    }
    if (!target.zone.isEmpty()) {
        return true;
    }
    const bool isSplit = m_entries.value(target.device).toMap()
        .value("zoneLayout").toMap().value("split").toBool();
    return !isSplit && !m_shapeZoned.contains(target.device);
}

bool LayoutEditor::canShape() const
{
    return selectionCount() == 1 && m_placements.contains(m_selected) && canShapeTarget(m_selected);
}

bool LayoutEditor::unsplitZoned() const
{
    return selectionCount() == 1 && selectedZone().isEmpty() && !split()
        && m_shapeZoned.contains(selected());
}

int LayoutEditor::defaultMatrixColumns(const Target &target) const
{
    const int count = int(m_leds.value(target).size());
    return count >= 2 ? int(std::ceil(std::sqrt(double(count)))) : 1;
}

QVariantMap LayoutEditor::shape() const
{
    const Shape current = shapeFor(m_selected);
    return {
        {"type", Shape::kindName(current.kind)},
        {"columns", current.kind == Shape::Kind::Matrix ? current.columns : defaultMatrixColumns(m_selected)},
        {"zigzag", current.zigzag},
        {"reverse", current.reverse}
    };
}

void LayoutEditor::setShapeKind(const QString &kind)
{
    if (!m_client || !canShape()) {
        return;
    }
    Shape next;
    if (kind == "line") {
        next.kind = Shape::Kind::Line;
    } else if (kind == "ring") {
        next.kind = Shape::Kind::Ring;
    } else if (kind == "frame") {
        next.kind = Shape::Kind::Frame;
    } else if (kind == "matrix") {
        next.kind = Shape::Kind::Matrix;
        next.columns = defaultMatrixColumns(m_selected);
    } else {
        return;
    }
    if (next.kind == shapeFor(m_selected).kind) {
        return;
    }
    m_client->setShape(m_selected, next);
}

void LayoutEditor::setShapeOption(const QString &option, const QVariant &value)
{
    if (!m_client || !canShape()) {
        return;
    }
    Shape next = shapeFor(m_selected);
    if (option == "reverse") {
        if (next.kind == Shape::Kind::Line) {
            return;
        }
        next.reverse = value.toBool();
    } else if (option == "zigzag") {
        if (next.kind != Shape::Kind::Matrix) {
            return;
        }
        next.zigzag = value.toBool();
    } else if (option == "columns") {
        if (next.kind != Shape::Kind::Matrix) {
            return;
        }
        bool ok = false;
        const double raw = value.toDouble(&ok);
        if (!ok || !std::isfinite(raw) || std::floor(raw) != raw
            || raw < 1 || raw > Shape::MaxColumns) {
            return;
        }
        next.columns = int(raw);
    } else {
        return;
    }
    m_client->setShape(m_selected, next);
}

void LayoutEditor::toggleSplit()
{
    if (m_client && canSplit()) {
        // Cancelling a drag rebuilds the rows, which would drop the expansion recorded below.
        m_client->cancelLayoutDrag();
        const auto id = selected();
        const auto key = deviceFoldKey(id);
        const bool splitting = !split();
        // Only an explicit split in the window unfolds the newly created zone rows.
        if (splitting) {
            m_expanded.insert(key);
        }
        m_client->toggleSplit(id);
        if (splitting && !split()) {
            m_expanded.remove(key);
        }
    }
}

QAbstractItemModel *LayoutEditor::rowModel() const
{
    return m_rowModel;
}

void LayoutEditor::setListView(const QString &view)
{
    const QString normalized = view == QStringLiteral("groups")
        ? QStringLiteral("groups") : QStringLiteral("devices");
    if (m_listView == normalized) {
        return;
    }
    m_listView = normalized;
    updateRows();
    emit listViewChanged();
    emit changed();
}

QString LayoutEditor::deviceFoldKey(const QString &id)
{
    return QStringLiteral("device:") + id;
}

QString LayoutEditor::groupFoldKey(const QString &id)
{
    return QStringLiteral("group:") + id;
}

QString LayoutEditor::targetRowKey(const Target &target)
{
    return target.zone.isEmpty()
        ? deviceFoldKey(target.device)
        : QStringLiteral("zone:") + target.device + QChar(0x1f) + target.zone;
}

QString LayoutEditor::selectedRowKey() const
{
    if (m_selected.isEmpty()) {
        return {};
    }
    const auto group = m_membership.value(m_selected);
    if (m_listView == QStringLiteral("groups") && !group.isEmpty()) {
        if (isWholeGroupSelected(group, m_selection) || isFolded(groupFoldKey(group))) {
            return groupFoldKey(group);
        }
    } else if (!selectedZone().isEmpty() && isFolded(deviceFoldKey(selected()))) {
        return deviceFoldKey(selected());
    }
    return targetRowKey(m_selected);
}

bool LayoutEditor::isWholeGroupSelected(const QString &groupId, const QList<Target> &selection) const
{
    const auto group = m_groups.value(groupId);
    if (group.members.isEmpty()) {
        return false;
    }
    for (const auto &member : group.members) {
        if (!selection.contains(member)) {
            return false;
        }
    }
    return true;
}

bool LayoutEditor::isFolded(const QString &key) const
{
    return m_foldableKeys.contains(key) && !m_expanded.contains(key);
}

void LayoutEditor::setFolded(const QString &key, bool folded)
{
    if (!m_foldableKeys.contains(key)) {
        return;
    }
    const bool changed = folded ? m_expanded.remove(key) : !m_expanded.contains(key);
    if (!folded) {
        m_expanded.insert(key);
    }
    if (changed) {
        updateRows();
    }
}

void LayoutEditor::toggleFolded(const QString &key)
{
    if (m_foldableKeys.contains(key)) {
        setFolded(key, m_expanded.contains(key));
    }
}

void LayoutEditor::unfoldForTarget(const Target &target)
{
    if (target.zone.isEmpty()) {
        return;
    }
    const auto key = deviceFoldKey(target.device);
    if (m_foldableKeys.contains(key)) {
        m_expanded.insert(key);
    }
}

void LayoutEditor::resetSelection()
{
    if (m_client && !m_selected.isEmpty()) {
        if (selectionCount() > 1) {
            const auto targets = selectedItems().keys();
            const auto groups = wholeGroups();
            if (!targets.isEmpty() || !groups.isEmpty()) {
                m_client->resetItems(targets, groups);
            }
        } else if (selectedZone().isEmpty() || m_placements.contains(m_selected)) {
            m_client->resetPlacement(selected(), selectedZone());
        }
    }
}

Placement LayoutEditor::current() const
{
    return m_placements.value(m_selected);
}

void LayoutEditor::setSelected(const QString &id)
{
    selectTarget({id, {}});
}

void LayoutEditor::select(const QString &id, const QString &zone)
{
    if (zone.isEmpty() || m_placements.contains({id, zone}) || m_membership.contains({id, zone})) {
        const auto mods = QGuiApplication::keyboardModifiers();
        selectTarget({id, zone}, mods & Qt::ShiftModifier, mods & Qt::ControlModifier);
    }
}

void LayoutEditor::selectMember(const QString &id, const QString &zone)
{
    if (zone.isEmpty() || m_placements.contains({id, zone}) || m_membership.contains({id, zone})) {
        const auto mods = QGuiApplication::keyboardModifiers();
        selectTarget({id, zone}, mods & Qt::ShiftModifier, true);
    }
}

void LayoutEditor::selectGroup(const QString &groupId)
{
    const auto group = m_groups.value(groupId);
    if (group.members.isEmpty()) {
        return;
    }
    Target primary;
    for (const auto &member : group.members) {
        if (isVisibleOnCanvas(member)) {
            primary = member;
            break;
        }
        if (primary.isEmpty() && m_placements.contains(member)) {
            primary = member;
        }
    }
    if (primary.isEmpty()) {
        primary = group.members.first();
    }
    const auto mods = QGuiApplication::keyboardModifiers();
    selectTarget(primary, mods & Qt::ShiftModifier, false);
}

QList<LayoutEditor::Target> LayoutEditor::members(const Target &target) const
{
    // Visibility applies to the stored group even when a plugin omits a
    // member. Only placement operations need the narrower selectedItems().
    const auto group = m_groups.value(m_membership.value(target));
    if (group.members.isEmpty() && !target.isEmpty()) {
        return {target};
    }
    return group.members;
}

QString LayoutEditor::selectedGroup() const
{
    const auto id = m_membership.value(m_selected);
    return selectionCount() > 1 && selectionCount() == m_groups.value(id).members.size()
        && isWholeGroupSelected(id, m_selection) ? id : QString{};
}

QStringList LayoutEditor::wholeGroups() const
{
    QStringList result;
    for (auto it = m_groups.begin(); it != m_groups.end(); ++it) {
        if (isWholeGroupSelected(it.key(), m_selection)) {
            result.append(it.key());
        }
    }
    return result;
}

QString LayoutEditor::groupToExtend() const
{
    QString id;
    for (const auto &target : m_selection) {
        const auto memberOf = m_membership.value(target);
        if (!memberOf.isEmpty()) {
            if (!id.isEmpty() && id != memberOf) {
                return {};
            }
            id = memberOf;
        }
    }
    return selectionCount() > m_groups.value(id).members.size() && isWholeGroupSelected(id, m_selection)
        ? id : QString{};
}

QString LayoutEditor::groupName() const
{
    return m_groups.value(selectionCount() == 1 ? m_membership.value(m_selected) : selectedGroup()).name;
}

bool LayoutEditor::canGroup() const
{
    if (selectionCount() < 2 || selectionCount() > Layout::MaxGroupSize || !groupName().isEmpty()) {
        return false;
    }
    auto remaining = m_groups;
    Layout::removeMembers(remaining, [this](const Target &t) { return m_selection.contains(t); });
    int count = selectionCount();
    for (const auto &group : std::as_const(remaining)) {
        count += group.members.size();
    }
    return remaining.size() < Layout::MaxGroups && count <= Layout::MaxMembers;
}

bool LayoutEditor::canUngroup() const
{
    return std::any_of(m_selection.begin(), m_selection.end(),
                       [this](const Target &t) { return m_membership.contains(t); });
}

void LayoutEditor::group()
{
    if (!m_client || !canGroup()) {
        return;
    }
    m_client->cancelLayoutDrag();
    auto groups = m_groups;
    const auto id = groupToExtend();
    if (!id.isEmpty()) {
        for (const auto &target : std::as_const(m_selection)) {
            if (!m_membership.contains(target)) {
                groups[id].members.append(target);
            }
        }
        m_client->setGroups(groups);
        return;
    }
    Layout::removeMembers(groups, [this](const Target &t) { return m_selection.contains(t); });
    int number = 1;
    QString name;
    do {
        name = tr("Group %1").arg(number++);
    } while (std::any_of(groups.cbegin(), groups.cend(),
                         [&](const auto &group) { return group.name == name; }));
    groups.insert(QUuid::createUuid().toString(QUuid::Id128), {name, m_selection});
    m_client->setGroups(groups);
}

void LayoutEditor::ungroup()
{
    if (m_client && canUngroup()) {
        m_client->cancelLayoutDrag();
        auto groups = m_groups;
        if (selectionCount() == 1) {
            Layout::removeMembers(groups, [this](const Target &target) { return target == m_selected; });
        } else {
            for (const auto &target : std::as_const(m_selection)) {
                groups.remove(m_membership.value(target));
            }
        }
        m_client->setGroups(groups);
    }
}

static bool ringOverlaps(const Placement &ring, const Placement &other, bool otherRing)
{
    // Scale the ring to a unit disk. Its rotation affects only the LED positions.
    const auto center = Layout::map(ring, {.5, .5});
    const auto normalized = [&](const QPointF &p) {
        return QPointF(2 * (p.x() - center.x()) / ring.width, 2 * (p.y() - center.y()) / ring.height);
    };
    constexpr double inside = 1.0 - 1e-9;
    if (otherRing) {
        const auto d = normalized(Layout::map(other, {.5, .5}));
        const double rx = other.width / ring.width;
        const double ry = other.height / ring.height;
        if (std::abs(d.x()) >= 1 + rx || std::abs(d.y()) >= 1 + ry) {
            return false;
        }
        if (qFuzzyCompare(rx, ry)) {
            return std::hypot(d.x(), d.y()) < rx + inside;
        }

        // For different aspect ratios, find the closest point on the second
        // ellipse. Its normal passes through the disk center, and the length
        // in ellipse coordinates decreases monotonically with t.
        const auto closest = [&](double t) {
            return QPointF(d.x() * rx * rx / (rx * rx + t), d.y() * ry * ry / (ry * ry + t));
        };
        double lo = 0, hi = std::hypot(rx * d.x(), ry * d.y());
        for (int i = 0; i < 60; ++i) {
            const double t = (lo + hi) / 2;
            const auto point = closest(t);
            if (std::hypot(point.x() / rx, point.y() / ry) > 1) {
                lo = t;
            } else {
                hi = t;
            }
        }
        return QLineF(d, closest(lo)).length() < inside;
    }

    const auto polygon = Layout::polygon(other);
    if (polygon.containsPoint(center, Qt::OddEvenFill)) {
        return true;
    }
    auto a = normalized(polygon.last());
    for (const auto &vertex : polygon) {
        const auto b = normalized(vertex);
        const auto edge = b - a;
        const auto t = qBound(0., -QPointF::dotProduct(a, edge) / QPointF::dotProduct(edge, edge), 1.);
        const auto nearest = a + edge * t;
        if (QPointF::dotProduct(nearest, nearest) < inside * inside) {
            return true;
        }
        a = b;
    }
    return false;
}

Layout::Order LayoutEditor::reordered(Layout::OrderAction action) const
{
    return Layout::reorder(m_placements, m_order, m_selection, action, [this](const Target &a, const Target &b) {
        const auto first = m_placements.value(a);
        const auto second = m_placements.value(b);
        if (isRing(a)) {
            return ringOverlaps(first, second, isRing(b));
        }
        if (isRing(b)) {
            return ringOverlaps(second, first, false);
        }
        return Layout::overlaps(first, second);
    }, m_hidden);
}

bool LayoutEditor::canReorder(Layout::OrderAction action) const
{
    return reordered(action) != m_order;
}

void LayoutEditor::reorder(Layout::OrderAction action)
{
    if (!m_client) {
        return;
    }
    const auto next = reordered(action);
    if (next != m_order) {
        m_client->setOrder(next);
    }
}

bool LayoutEditor::canBringToFront() const { return canReorder(Layout::OrderAction::Front); }
bool LayoutEditor::canBringForward() const { return canReorder(Layout::OrderAction::Forward); }
bool LayoutEditor::canSendBackward() const { return canReorder(Layout::OrderAction::Backward); }
bool LayoutEditor::canSendToBack() const { return canReorder(Layout::OrderAction::Back); }

void LayoutEditor::bringToFront() { reorder(Layout::OrderAction::Front); }
void LayoutEditor::bringForward() { reorder(Layout::OrderAction::Forward); }
void LayoutEditor::sendBackward() { reorder(Layout::OrderAction::Backward); }
void LayoutEditor::sendToBack() { reorder(Layout::OrderAction::Back); }

void LayoutEditor::updateVisiblePlacements()
{
    // All changes to geometry, inactive zones, groups, shapes and visibility flow through here.
    m_arrangeChanges.reset();
    m_visible = m_placements;
    for (const auto &target : m_hidden) {
        m_visible.remove(target);
    }
    m_groupBoxes.clear();
    for (auto it = m_groups.cbegin(); it != m_groups.cend(); ++it) {
        Layout::Items visible;
        for (const auto &member : it->members) {
            if (isVisibleOnCanvas(member)) {
                visible.insert(member, m_visible.value(member));
            }
        }
        if (!visible.isEmpty()) {
            m_groupBoxes.insert(it.key(), Layout::bounds(visible, it->rotation,
                [this](const Target &target) { return isRing(target); }));
        }
    }
}

Layout::Items LayoutEditor::visibleSelectedItems() const
{
    Layout::Items visible;
    for (const auto &target : m_selection) {
        if (isVisibleOnCanvas(target)) {
            visible.insert(target, m_placements.value(target));
        }
    }
    return visible;
}

bool LayoutEditor::hasVisibleSelection() const
{
    return std::any_of(m_selection.cbegin(), m_selection.cend(),
                       [this](const Target &t) { return isVisibleOnCanvas(t); });
}

QList<LayoutEditor::Target> LayoutEditor::visibilityTargetsForSelection() const
{
    if (selectionCount() == 1 && selectedZone().isEmpty() && split()) {
        return m_rowTargets.value(deviceFoldKey(selected()));
    }
    return m_selection;
}

bool LayoutEditor::canToggleVisibility() const
{
    return !visibilityTargetsForSelection().isEmpty();
}

bool LayoutEditor::selectionAllHidden() const
{
    const auto targets = visibilityTargetsForSelection();
    return !targets.isEmpty() && std::all_of(targets.cbegin(), targets.cend(),
                                             [this](const Target &t) { return isHidden(t); });
}

bool LayoutEditor::selectionAnyHidden() const
{
    const auto targets = visibilityTargetsForSelection();
    return std::any_of(targets.cbegin(), targets.cend(),
                       [this](const Target &t) { return isHidden(t); });
}

void LayoutEditor::applyVisibility(const QList<Target> &targets, std::optional<bool> hide)
{
    if (!m_client || targets.isEmpty()) {
        return;
    }
    const bool targetHidden = hide ? *hide
        : std::any_of(targets.cbegin(), targets.cend(),
                      [this](const Target &t) { return !isHidden(t); });
    auto next = m_hidden;
    for (const auto &target : targets) {
        if (targetHidden) {
            next.insert(target);
        } else {
            next.erase(target);
        }
    }
    if (next.size() <= Layout::MaxHidden && next != m_hidden) {
        m_client->setHidden(next);
    }
}

void LayoutEditor::toggleSelectionVisibility()
{
    applyVisibility(visibilityTargetsForSelection());
}

void LayoutEditor::setSelectionHidden(bool hidden)
{
    applyVisibility(visibilityTargetsForSelection(), hidden);
}

void LayoutEditor::toggleRowVisibility(const QString &rowKey)
{
    applyVisibility(m_rowTargets.value(rowKey));
}

void LayoutEditor::showAll()
{
    if (m_client && !m_hidden.empty()) {
        m_client->setHidden({});
    }
}

Layout::Items LayoutEditor::arrangeChanges() const
{
    if (m_visible.isEmpty()) {
        return {};
    }
    if (m_arrangeChanges) {
        return *m_arrangeChanges;
    }
    Layout::Items all = m_placements;
    all.insert(m_inactive);
    const auto arranged = Layout::arrange(all, m_groups, m_visible.keys(), m_selection,
        [this](const Target &target) { return isRing(target); });
    Layout::Items changes;
    for (auto it = arranged.cbegin(); it != arranged.cend(); ++it) {
        if (!(it.value() == all.value(it.key()))) {
            changes.insert(it.key(), it.value());
        }
    }
    m_arrangeChanges = changes;
    return changes;
}

bool LayoutEditor::canArrange() const
{
    return m_gesture != Gesture::Drag && !arrangeChanges().isEmpty();
}

void LayoutEditor::arrange()
{
    if (!m_client || m_gesture != Gesture::Idle) {
        return;
    }
    const auto changes = arrangeChanges();
    if (!changes.isEmpty()) {
        m_client->setItems(changes, true);
    }
}

static bool targetsOverlap(const Layout::Target &a, const Layout::Target &b)
{
    return a.device == b.device && (a.zone.isEmpty() || b.zone.isEmpty() || a.zone == b.zone);
}

QList<LayoutEditor::Target> LayoutEditor::normalizeIdentifyTargets(const QList<Target> &raw)
{
    QSet<QString> wholeDevices;
    for (const auto &target : raw) {
        if (!target.device.isEmpty() && target.zone.isEmpty()) {
            wholeDevices.insert(target.device);
        }
    }
    QList<Target> result;
    result.reserve(raw.size());
    std::set<Target> seen;
    for (const auto &target : raw) {
        if (target.device.isEmpty()) {
            continue;
        }
        if (!target.zone.isEmpty() && wholeDevices.contains(target.device)) {
            continue;
        }
        if (seen.insert(target).second) {
            result.append(target);
            if (result.size() >= Layout::MaxMembers) {
                break;
            }
        }
    }
    return result;
}

QList<LayoutEditor::Target> LayoutEditor::knownIdentifyTargets(const QList<Target> &targets,
                                                               bool runningOnly) const
{
    QHash<QString, QVariantMap> byId;
    for (const auto &value : m_devices) {
        const auto device = value.toMap();
        byId.insert(device.value("id").toString(), device);
    }
    QList<Target> result;
    result.reserve(targets.size());
    for (const auto &target : targets) {
        const auto it = byId.constFind(target.device);
        if (it == byId.cend()) {
            continue;
        }
        if (runningOnly && it->value("state").toString() != QStringLiteral("running")) {
            continue;
        }
        if (!target.zone.isEmpty()) {
            const auto zones = it->value("zones").toList();
            const bool found = std::any_of(zones.cbegin(), zones.cend(),
                [&target](const QVariant &z) { return z.toMap().value("id").toString() == target.zone; });
            if (!found) {
                continue;
            }
        }
        result.append(target);
    }
    return result;
}

bool LayoutEditor::isTargetIdentifying(const Target &target) const
{
    return std::any_of(m_identifyTargets.cbegin(), m_identifyTargets.cend(),
        [&target](const Target &active) { return targetsOverlap(target, active); });
}

bool LayoutEditor::isIdentifyingTargets(const QList<Target> &raw) const
{
    if (!m_client || m_identifyTargets.isEmpty()) {
        return false;
    }
    const auto normalized = normalizeIdentifyTargets(raw);
    if (normalized.isEmpty()) {
        return false;
    }
    const std::set<Target> activeSet(m_identifyTargets.cbegin(), m_identifyTargets.cend());
    const auto blinkable = knownIdentifyTargets(normalized, true);
    if (!blinkable.isEmpty()) {
        const std::set<Target> blinkableSet(blinkable.cbegin(), blinkable.cend());
        if (activeSet == blinkableSet) {
            return true;
        }
    }
    // Also match when the daemon pruned a member from our own active request before devices refresh.
    const auto &lastReq = m_client->lastIdentifyRequest();
    if (!lastReq.isEmpty()) {
        const std::set<Target> normalizedSet(normalized.cbegin(), normalized.cend());
        const std::set<Target> lastReqSet(lastReq.cbegin(), lastReq.cend());
        if (normalizedSet == lastReqSet
            && std::all_of(activeSet.cbegin(), activeSet.cend(),
                           [&normalizedSet](const Target &t) { return normalizedSet.count(t) > 0; })) {
            return true;
        }
    }
    return false;
}

bool LayoutEditor::canIdentify() const
{
    return m_connected && m_client && !normalizeIdentifyTargets(m_selection).isEmpty();
}

bool LayoutEditor::selectionIdentifying() const
{
    return isIdentifyingTargets(m_selection);
}

void LayoutEditor::identifyTargets(const QList<Target> &raw)
{
    if (!m_client || !m_client->connected()) {
        return;
    }
    const auto normalized = normalizeIdentifyTargets(raw);
    if (normalized.isEmpty()) {
        return;
    }
    if (isIdentifyingTargets(normalized)) {
        m_client->stopIdentify();
        return;
    }
    // Drop remembered/unplugged devices and unreported zones when at least one known target exists,
    // so an unplugged group member does not fail the whole request; send normalized otherwise so
    // the daemon reports its clear error.
    const auto known = knownIdentifyTargets(normalized, false);
    m_client->startIdentify(known.isEmpty() ? normalized : known, normalized);
}

void LayoutEditor::identifyAt(QPointF point)
{
    const auto hitList = hits(point);
    if (hitList.isEmpty()) {
        return;
    }
    const auto target = hitList.contains(m_selected) ? m_selected : hitList.first();
    const auto group = m_membership.value(target);
    const bool isolated = !group.isEmpty() && m_selection.contains(target)
        && !isWholeGroupSelected(group, m_selection);
    identifyTargets(isolated ? QList<Target>{target} : members(target));
}

void LayoutEditor::identifySelection()
{
    identifyTargets(m_selection);
}

void LayoutEditor::identify(const QString &id, const QString &zone)
{
    const Target target{id, zone};
    if (zone.isEmpty() || m_placements.contains(target) || m_membership.contains(target) || isHidden(target)) {
        identifyTargets(members(target));
    }
}

void LayoutEditor::identifyMember(const QString &id, const QString &zone)
{
    const Target target{id, zone};
    if (zone.isEmpty() || m_placements.contains(target) || m_membership.contains(target) || isHidden(target)) {
        identifyTargets({target});
    }
}

void LayoutEditor::identifyGroup(const QString &groupId)
{
    const auto group = m_groups.value(groupId);
    if (!group.members.isEmpty()) {
        identifyTargets(group.members);
    }
}

bool LayoutEditor::canCopySize() const
{
    return m_gesture != Gesture::Drag && selectionCount() == 1 && m_placements.contains(m_selected);
}

LayoutEditor::PastePlan LayoutEditor::buildPastePlan(bool withShape) const
{
    if (m_gesture == Gesture::Drag || !m_copied || !m_placements.contains(m_selected)) {
        return {};
    }
    const auto items = selectedItems();
    if (items.isEmpty() || items.size() > Layout::MaxMembers) {
        return {};
    }
    PastePlan plan;
    plan.valid = true;
    for (auto it = items.cbegin(); it != items.cend(); ++it) {
        const auto &target = it.key();
        const auto &current = it.value();
        const bool zone = !target.zone.isEmpty();
        const QPointF center = Layout::map(current, {0.5, 0.5});
        const double low = zone ? -3.0 : 0.0;
        const double high = zone ? 4.0 : 1.0;
        const auto placeCenter = [low, high](double c, double half) {
            double pos = qBound(low - half, c - half, high - half);
            // Reconstructing an edge center can round one ulp past the wire limits.
            if (pos + half < low) {
                pos = std::nextafter(pos, high);
            } else if (pos + half > high) {
                pos = std::nextafter(pos, low);
            }
            return pos;
        };
        const Placement candidate{
            placeCenter(center.x(), m_copied->width / 2.0),
            placeCenter(center.y(), m_copied->height / 2.0),
            m_copied->width,
            m_copied->height,
            m_copied->rotation
        };
        Placement validated;
        if (!Layout::placementFromJson(Layout::json(candidate), &validated, nullptr, zone)) {
            return {};
        }
        if (current.width != validated.width || current.height != validated.height
            || current.rotation != validated.rotation) {
            plan.placements.insert(target, validated);
        }
        if (canShapeTarget(target)) {
            plan.hasShapeTarget = true;
            if (withShape && m_copied->shape) {
                plan.shapes.insert(target, *m_copied->shape);
            }
        }
    }
    return plan;
}

bool LayoutEditor::canPasteSize() const
{
    return buildPastePlan(false).valid;
}

bool LayoutEditor::canPasteShape() const
{
    if (!m_copied || !m_copied->shape) {
        return false;
    }
    const auto plan = buildPastePlan(true);
    return plan.valid && plan.hasShapeTarget;
}

void LayoutEditor::copySize()
{
    if (m_gesture != Gesture::Idle || !canCopySize()) {
        return;
    }
    const Placement p = current();
    CopiedStyle style{p.width, p.height, p.rotation, {}};
    if (canShapeTarget(m_selected)) {
        style.shape = shapeFor(m_selected);
    }
    m_copied = style;
    emit changed();
}

void LayoutEditor::pasteSize(bool withShape)
{
    if (!m_client || m_gesture != Gesture::Idle) {
        return;
    }
    if (withShape && !canPasteShape()) {
        return;
    }
    const auto plan = buildPastePlan(withShape);
    if (!plan.valid || (plan.placements.isEmpty() && plan.shapes.isEmpty())) {
        return;
    }
    m_client->setItemsAndShapes(plan.placements, plan.shapes);
}

QString LayoutEditor::customZoneName() const
{
    return m_entries.value(selected()).toMap().value("customZoneNames").toMap().value(selectedZone()).toString();
}

void LayoutEditor::renameZone(const QString &name)
{
    if (m_client && selectionCount() == 1 && !selectedZone().isEmpty() && m_placements.contains(m_selected)) {
        m_client->renameZone(m_selected, name);
    }
}

void LayoutEditor::renameGroup(const QString &name)
{
    if (m_client && !groupName().isEmpty() && Profiles::validName(name)) {
        m_client->cancelLayoutDrag();
        auto groups = m_groups;
        groups[m_membership.value(m_selected)].name = name.trimmed();
        m_client->setGroups(groups);
    }
}

void LayoutEditor::isolate()
{
    selectTarget(m_selected, false, true);
}

LayoutEditor::Target LayoutEditor::nextTarget(int direction, bool unselected) const
{
    // The first visible member is the group's stop, even after clicking a later member.
    QMap<QString, Target> first;
    QList<Target> stops;
    for (auto it = m_visible.begin(); it != m_visible.end(); ++it) {
        const auto id = m_membership.value(it.key());
        if (!id.isEmpty()) {
            if (first.contains(id)) {
                continue;
            }
            first.insert(id, it.key());
        }
        stops.append(it.key());
    }
    const auto current = first.value(m_membership.value(m_selected), m_selected);
    auto index = std::lower_bound(stops.cbegin(), stops.cend(), current) - stops.cbegin();
    if (direction > 0 && index < stops.size() && stops.at(index) == current) {
        ++index;
    }
    if (direction < 0) {
        --index;
    }
    for (qsizetype i = 0; i < stops.size(); ++i, index += direction) {
        const auto target = stops.at((index + stops.size()) % stops.size());
        const auto group = m_membership.value(target);
        if (!unselected || (group.isEmpty() ? !m_selection.contains(target)
                                           : !isWholeGroupSelected(group, m_selection))) {
            return target;
        }
    }
    return {};
}

void LayoutEditor::extend(bool skip)
{
    if (!hasVisibleSelection()) {
        cycle(1);
        return;
    }
    const auto next = nextTarget(1, true);
    if (next.isEmpty()) {
        return;
    }
    auto selection = m_selection;
    if (skip) {
        for (const auto &member : members(m_selected)) {
            selection.removeOne(member);
        }
    }
    for (const auto &target : members(next)) {
        if (!selection.contains(target)) {
            selection.append(target);
        }
    }
    setSelection(selection, next);
}

void LayoutEditor::selectTarget(const Target &target, bool toggle, bool single)
{
    const auto picked = single && !target.isEmpty() ? QList<Target>{target} : members(target);
    if (!toggle || !m_placements.contains(m_selected) || !m_placements.contains(target)) {
        setSelection(picked, target);
        return;
    }
    auto selection = m_selection;
    const bool remove = selection.contains(target);
    for (const auto &item : picked) {
        selection.removeOne(item);
        if (!remove) {
            selection.append(item);
        }
    }
    setSelection(selection, remove ? selection.value(selection.size() - 1) : target);
}

bool LayoutEditor::setSelection(QList<Target> targets, Target primary)
{
    // An all-empty group still needs a primary member for rename and ungroup.
    if (!m_placements.contains(primary) && m_membership.contains(primary)) {
        const auto active = std::find_if(targets.cbegin(), targets.cend(),
            [this](const Target &t) { return m_placements.contains(t); });
        if (active != targets.cend()) {
            primary = *active;
        }
    }
    if (m_selected == primary && m_selection == targets) {
        return false;
    }
    if (m_gesture != Gesture::Idle && m_gesture != Gesture::Pan) {
        mouseUngrabEvent();
    }
    const auto previousSelection = m_selection;
    const auto previousPrimary = m_selected;
    m_clicked = {};
    m_arrangeChanges.reset();
    m_selection = targets;
    m_selected = primary;
    m_selectedPlaced = m_entries.contains(selected());
    if (m_listView == QStringLiteral("groups")) {
        for (const auto &target : std::as_const(m_selection)) {
            const auto groupId = m_membership.value(target);
            if (!groupId.isEmpty()) {
                // Keep whole-group selections folded; unfold when isolating or picking a single member.
                if (!isWholeGroupSelected(groupId, m_selection)
                    && (!previousSelection.contains(target)
                        || (target == m_selected && !(previousPrimary == m_selected))
                        || isWholeGroupSelected(groupId, previousSelection))) {
                    const auto key = groupFoldKey(groupId);
                    if (m_foldableKeys.contains(key)) {
                        m_expanded.insert(key);
                    }
                }
            } else if (!target.zone.isEmpty()
                       && (!previousSelection.contains(target)
                           || (target == m_selected && !(previousPrimary == m_selected)))) {
                unfoldForTarget(target);
            }
        }
    } else {
        for (const auto &target : std::as_const(m_selection)) {
            if (!target.zone.isEmpty()
                && (!previousSelection.contains(target)
                    || (target == m_selected && !(previousPrimary == m_selected)))) {
                unfoldForTarget(target);
            }
        }
    }
    updateRows();
    updateHover(m_pointer);
    emit selectedChanged();
    emit changed();
    return true;
}

void LayoutEditor::updateRows()
{
    const auto &baseRows = m_listView == QStringLiteral("groups") ? m_groupBaseRows : m_deviceBaseRows;
    QHash<QString, int> selectedChildren;
    // A folded row controls the same children it summarizes, even in Groups
    // view where a split controller lists only its ungrouped zones.
    m_rowTargets.clear();
    for (const auto &value : baseRows) {
        const auto row = value.toMap();
        const auto parentKey = row.value("parentFoldKey").toString();
        const Target target{row.value("id").toString(), row.value("zone").toString()};
        if (!parentKey.isEmpty() && m_selection.contains(target)) {
            ++selectedChildren[parentKey];
        }
        if (m_placements.contains(target) || m_membership.contains(target) || isHidden(target)) {
            m_rowTargets[row.value("rowKey").toString()].append(target);
            if (!parentKey.isEmpty()) {
                m_rowTargets[parentKey].append(target);
            }
        }
    }

    QVariantList rows;
    rows.reserve(baseRows.size());
    for (const auto &value : baseRows) {
        auto row = value.toMap();
        const auto parentKey = row.value("parentFoldKey").toString();
        if (!parentKey.isEmpty() && !m_expanded.contains(parentKey)) {
            continue;
        }
        const auto kind = row.value("kind").toString();
        const auto foldKey = row.value("foldKey").toString();
        const bool foldable = !foldKey.isEmpty();
        const int selectedCount = foldable ? selectedChildren.value(foldKey) : 0;
        bool selected = false;
        QString group;
        if (kind == QStringLiteral("group")) {
            selected = isWholeGroupSelected(row.value("groupId").toString(), m_selection);
        } else if (kind != QStringLiteral("section")) {
            const Target target{row.value("id").toString(), row.value("zone").toString()};
            selected = m_selection.contains(target);
            if (m_listView != QStringLiteral("groups")) {
                group = m_groups.value(m_membership.value(target)).name;
            }
        }
        const auto targets = m_rowTargets.value(row.value("rowKey").toString());
        const int hiddenCount = std::count_if(targets.begin(), targets.end(),
            [this](const Target &target) { return isHidden(target); });
        row.insert("selected", selected);
        row.insert("group", group);
        row.insert("folded", foldable && !m_expanded.contains(foldKey));
        row.insert("selectedChildCount", selectedCount);
        row.insert("hasSelectedChild", selectedCount > 0 && !selected);
        const bool selectable = !row.value("empty").toBool() || kind == QStringLiteral("member") || !group.isEmpty();
        row.insert("selectable", selectable);
        row.insert("canHide", !targets.isEmpty() && (selectable || hiddenCount > 0));
        row.insert("hidden", hiddenCount > 0 && hiddenCount == targets.size());
        row.insert("hiddenChildCount", hiddenCount);
        bool identifying = false;
        if (kind == QStringLiteral("group")) {
            const auto &groupMembers = m_groups.value(row.value("groupId").toString()).members;
            const bool any = std::any_of(groupMembers.cbegin(), groupMembers.cend(),
                [this](const Target &member) { return isTargetIdentifying(member); });
            identifying = any && (!m_expanded.contains(foldKey) || isIdentifyingTargets(groupMembers));
        } else if (kind != QStringLiteral("section")) {
            const Target target{row.value("id").toString(), row.value("zone").toString()};
            if (foldable && m_expanded.contains(foldKey)) {
                identifying = m_identifyTargets.contains(target);
            } else {
                identifying = isTargetIdentifying(target);
            }
        }
        row.insert("identifying", identifying);
        rows.append(row);
    }
    if (rows != m_rows) {
        m_rows = rows;
        m_rowModel->sync(m_rows);
        emit rowsChanged();
    }
}

Layout::Items LayoutEditor::selectedItems() const
{
    Layout::Items items;
    for (const auto &target : m_selection) {
        if (m_placements.contains(target)) {
            items.insert(target, m_placements.value(target));
        } else if (m_inactive.contains(target)) {
            items.insert(target, m_inactive.value(target));
        }
    }
    return items;
}

Placement LayoutEditor::selectionBox() const
{
    if (selectionCount() <= 1) {
        return current();
    }
    const auto id = selectedGroup();
    if (m_groupBoxes.contains(id)) {
        return m_groupBoxes.value(id);
    }
    const auto visible = visibleSelectedItems();
    return Layout::bounds(visible.isEmpty() ? selectedItems() : visible, m_groups.value(id).rotation,
                          [this](const Target &target) { return isRing(target); });
}

void LayoutEditor::clientChanged()
{
    const bool endedDrag = m_gesture == Gesture::Drag && m_client && !m_client->layoutDragging();
    if (endedDrag) {
        // The client ended the drag, for example to reset the device or apply a profile.
        m_gesture = Gesture::Idle;
        m_clicked = {};
    }
    // Preview frames arrive much more often than layout or device changes. Keep JSON
    // conversion and LED mapping off the paint path.
    const auto entries = m_client ? m_client->layout() : QVariantMap{};
    const auto devices = m_client ? m_client->devices() : QVariantList{};
    const auto groups = m_client ? m_client->groups() : Layout::Groups{};
    const auto order = m_client ? m_client->order() : Layout::Order{};
    const Layout::Hidden empty;
    const auto &hidden = m_client ? m_client->hidden() : empty;
    const QList<Target> emptyIdentify;
    const auto &identifyTargets = m_client ? m_client->identifyTargets() : emptyIdentify;
    const bool connected = m_client && m_client->connected();
    const bool identifyChanged = identifyTargets != m_identifyTargets;
    const bool connectedChanged = connected != m_connected;
    if (entries == m_entries && devices == m_devices && groups == m_groups
        && order == m_order && hidden == m_hidden && !identifyChanged && !connectedChanged) {
        if (endedDrag) {
            emit changed();
        }
        return;
    }
    m_connected = connected;
    if (identifyChanged) {
        m_identifyTargets = identifyTargets;
    }
    const auto previousHover = hoverName();
    if (m_order != order) {
        m_order = order;
        m_clicked = {};
    }
    const bool hiddenChanged = m_hidden != hidden;
    // A hidden zone missing from the device needs its own row until it is shown.
    const auto needsRow = [this](const Target &target) {
        return !target.zone.isEmpty() && !m_placements.contains(target) && !m_inactive.contains(target);
    };
    const bool rebuildRows = hiddenChanged
        && (std::any_of(hidden.begin(), hidden.end(), needsRow)
            || std::any_of(m_hidden.begin(), m_hidden.end(), needsRow));
    if (hiddenChanged) {
        m_hidden = hidden;
        m_clicked = {};
    }
    if (!rebuildRows && entries == m_entries && devices == m_devices && groups == m_groups) {
        if (hiddenChanged) {
            updateVisiblePlacements();
        }
        if (hiddenChanged || identifyChanged) {
            updateRows();
        }
        updateHover(m_pointer);
        if (previousHover != hoverName()) {
            emit hoverChanged();
        }
        emit changed();
        return;
    }
    const auto previousMembership = m_membership;
    const auto previousGroups = m_groups;
    if (m_groups != groups) {
        m_groups = groups;
        m_membership.clear();
        for (auto it = groups.begin(); it != groups.end(); ++it) {
            for (const auto &member : it->members) {
                m_membership.insert(member, it.key());
            }
        }
    }
    m_entries = entries;
    m_devices = devices;
    m_placements.clear();
    m_inactive.clear();
    m_leds.clear();
    m_shapes.clear();
    m_zoneNames.clear();
    m_zoned.clear();
    m_shapeZoned.clear();
    QVariantList deviceRows;
    QVariantList ungroupedRows;
    QMap<Target, QVariantMap> targetInfo;
    QSet<QString> foldableKeys;
    QMap<QString, QJsonObject> details;
    for (const auto &value : devices) {
        const auto device = QJsonObject::fromVariantMap(value.toMap());
        details.insert(device.value("id").toString(), device);
    }
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        const auto id = it.key();
        const auto entry = it.value().toMap();
        const auto device = details.value(id);
        const auto state = entry.value("zoneLayout").toMap();
        const auto stored = state.value("placements").toMap();
        const bool connected = entry.value("connected", true).toBool();
        const bool split = state.value("split").toBool();
        auto zones = device.value("zones").toArray();
        const bool detailed = connected && !device.isEmpty();
        if (!detailed) {
            zones = {};
            const auto names = entry.value("zoneNames").toMap();
            auto keys = stored.keys() + names.keys();
            keys.removeDuplicates();
            for (auto mit = m_membership.cbegin(); mit != m_membership.cend(); ++mit) {
                if (mit.key().device == id && !mit.key().zone.isEmpty() && !keys.contains(mit.key().zone)) {
                    keys.append(mit.key().zone);
                }
            }
            for (const auto &target : std::as_const(m_hidden)) {
                if (target.device == id && !target.zone.isEmpty() && !keys.contains(target.zone)) {
                    keys.append(target.zone);
                }
            }
            keys.sort();
            for (const auto &key : keys) {
                zones.append(QJsonObject{{"id", key}, {"name", names.value(key, key).toString()}});
            }
        }
        // An unplugged device can only be split if its zones were placed before.
        if (detailed ? !zones.isEmpty() : !stored.isEmpty()) {
            m_zoned.insert(id);
        }
        const bool hasZones = detailed
            ? !zones.isEmpty()
            : (!stored.isEmpty()
               || !entry.value("zoneNames").toMap().isEmpty()
               || !entry.value("customZoneNames").toMap().isEmpty()
               || !entry.value("zoneShapes").toMap().isEmpty());
        if (hasZones) {
            m_shapeZoned.insert(id);
        }
        const auto rawDeviceName = entry.value("name", id);
        const auto devState = device.value("state").toString();
        const auto devError = device.value("error").toString();
        const QVariantMap baseDeviceRow{
            {"rowKey", targetRowKey({id, {}})}, {"kind", QStringLiteral("device")},
            {"id", id}, {"zone", QString()}, {"name", rawDeviceName},
            {"deviceName", rawDeviceName}, {"connected", connected},
            {"state", devState}, {"error", devError},
            {"foldKey", QString()}, {"foldable", false}, {"childCount", 0},
            {"parentFoldKey", QString()}};
        const qsizetype deviceRowIndex = deviceRows.size();
        deviceRows.append(baseDeviceRow);
        targetInfo.insert({id, {}}, baseDeviceRow);

        Placement whole;
        if (!Layout::placementFromJson(Layout::geometry(entry), &whole, nullptr)) {
            if (!m_membership.contains({id, {}})) {
                ungroupedRows.append(baseDeviceRow);
            }
            continue;
        }
        if (!split) {
            const Target key{id, {}};
            m_placements.insert(key, whole);
            Shape deviceShape;
            if (!hasZones && Shape::fromJson(QJsonValue::fromVariant(entry.value("shape")), &deviceShape)
                && !deviceShape.isDefault()) {
                m_shapes.insert(key, deviceShape);
                const auto samples = Shape::samples(
                    deviceShape, int(device.value("leds").toArray().size()), whole);
                auto &dots = m_leds[key];
                dots.reserve(samples.size());
                for (const auto &sample : samples) {
                    dots.append(sample.center);
                }
            } else {
                for (const auto &led : device.value("leds").toArray()) {
                    m_leds[key].append(Layout::ledPoint(device, led.toObject(), whole));
                }
            }
            if (!m_membership.contains(key)) {
                ungroupedRows.append(baseDeviceRow);
            }
            continue;
        }
        const auto reportedCount = zones.size();
        if (detailed) {
            const auto names = entry.value("zoneNames").toMap();
            // Stored members remain reachable for removal even after a plugin drops a zone.
            const auto appendMissing = [&](const Target &target) {
                if (target.device != id || target.zone.isEmpty()) {
                    return;
                }
                const auto reported = [&](const QJsonValue &zone) {
                    return zone.toObject().value("id") == target.zone;
                };
                if (std::none_of(zones.constBegin(), zones.constEnd(), reported)) {
                    zones.append(QJsonObject{{"id", target.zone},
                        {"name", names.value(target.zone, target.zone).toString()}});
                }
            };
            for (const auto &target : std::as_const(m_hidden)) {
                appendMissing(target);
            }
            for (auto it = m_membership.cbegin(); it != m_membership.cend(); ++it) {
                appendMissing(it.key());
            }
        }
        QString foldKey;
        if (!zones.isEmpty()) {
            foldKey = deviceFoldKey(id);
            foldableKeys.insert(foldKey);
            auto deviceRow = deviceRows[deviceRowIndex].toMap();
            deviceRow.insert("foldKey", foldKey);
            deviceRow.insert("foldable", true);
            deviceRow.insert("childCount", int(zones.size()));
            deviceRows[deviceRowIndex] = deviceRow;
        }
        QVariantList ungroupedZones;
        for (qsizetype i = 0; i < zones.size(); ++i) {
            const auto zone = zones.at(i).toObject();
            const Target key{id, zone.value("id").toString()};
            const auto name = zone.value("name").toString();
            m_zoneNames.insert(key, name);
            const auto indices = zone.value("leds").toArray();
            // Without the device its LEDs are unknown, but a saved placement still shows.
            const bool empty = indices.isEmpty() && (detailed || !stored.contains(key.zone));
            const QVariantMap zoneRow{
                {"rowKey", targetRowKey(key)}, {"kind", QStringLiteral("zone")},
                {"id", id}, {"zone", key.zone}, {"name", name},
                {"customName", entry.value("customZoneNames").toMap().value(key.zone)},
                {"deviceName", rawDeviceName}, {"connected", connected},
                {"state", devState}, {"error", devError}, {"empty", empty},
                {"foldKey", QString()}, {"foldable", false}, {"childCount", 0},
                {"parentFoldKey", foldKey}};
            deviceRows.append(zoneRow);
            targetInfo.insert(key, zoneRow);
            if (!m_membership.contains(key)) {
                ungroupedZones.append(zoneRow);
            }
            // A missing member has no geometry the connected plugin will accept.
            if (i >= reportedCount || (empty && !m_membership.contains(key))) {
                continue;
            }
            const auto seed = Layout::zonePlacementFromWhole(device, zone, whole);
            Placement p = seed;
            if (stored.contains(key.zone) && !Layout::placementFromJson(
                    QJsonObject::fromVariantMap(stored.value(key.zone).toMap()), &p, nullptr, true)) {
                continue;
            }
            if (empty) {
                m_inactive.insert(key, p);
                continue;
            }
            m_placements.insert(key, p);
            // Mirror sampleZones: shaped zones always use Shape::samples, while default Line
            // keeps the exact whole-grid path for unmoved zones.
            auto &dots = m_leds[key];
            Shape zoneShape;
            if (Shape::fromJson(QJsonValue::fromVariant(
                    entry.value("zoneShapes").toMap().value(key.zone)), &zoneShape)
                && !zoneShape.isDefault()) {
                m_shapes.insert(key, zoneShape);
                const auto samples = Shape::samples(zoneShape, int(indices.size()), p);
                dots.reserve(samples.size());
                for (const auto &sample : samples) {
                    dots.append(sample.center);
                }
            } else if (p == seed) {
                const auto leds = device.value("leds").toArray();
                for (const auto &index : indices) {
                    dots.append(Layout::ledPoint(device, leds.at(index.toInt()).toObject(), whole));
                }
            } else {
                for (const auto &position : zone.value("positions").toArray()) {
                    const auto xy = position.toArray();
                    dots.append(Layout::ledPoint(zone, {{"x", xy.at(0)}, {"y", xy.at(1)}}, p));
                }
            }
        }
        // Keep a split controller's ungrouped zones folded under its device row so the
        // Not grouped section stays compact; when all zones are grouped, keep the controller
        // row without an arrow so its brightness, rejoin and setup controls stay reachable.
        auto controllerRow = baseDeviceRow;
        if (!ungroupedZones.isEmpty()) {
            controllerRow.insert("foldKey", foldKey);
            controllerRow.insert("foldable", true);
            controllerRow.insert("childCount", int(ungroupedZones.size()));
        }
        ungroupedRows.append(controllerRow);
        for (const auto &zoneRow : std::as_const(ungroupedZones)) {
            ungroupedRows.append(zoneRow);
        }
    }

    QVariantList groupRows;
    auto groupIds = m_groups.keys();
    std::sort(groupIds.begin(), groupIds.end(), [this](const QString &a, const QString &b) {
        const int cmp = QString::compare(m_groups.value(a).name, m_groups.value(b).name,
                                         Qt::CaseInsensitive);
        return cmp != 0 ? cmp < 0 : a < b;
    });
    for (const auto &groupId : std::as_const(groupIds)) {
        const auto &group = m_groups.value(groupId);
        const auto foldKey = groupFoldKey(groupId);
        if (!group.members.isEmpty()) {
            foldableKeys.insert(foldKey);
        }
        // Keep member identities on folded headers so focus can follow a removed row.
        QStringList memberKeys;
        for (const auto &member : group.members) {
            memberKeys.append(targetRowKey(member));
        }
        groupRows.append(QVariantMap{
            {"memberKeys", memberKeys},
            {"rowKey", foldKey}, {"kind", QStringLiteral("group")},
            {"groupId", groupId}, {"id", QString()}, {"zone", QString()},
            {"name", group.name}, {"connected", true},
            {"foldKey", group.members.isEmpty() ? QString() : foldKey},
            {"foldable", !group.members.isEmpty()},
            {"childCount", int(group.members.size())},
            {"parentFoldKey", QString()}});
        for (const auto &member : group.members) {
            auto info = targetInfo.value(member);
            if (info.isEmpty()) {
                info = QVariantMap{
                    {"id", member.device}, {"zone", member.zone},
                    {"name", member.zone.isEmpty() ? member.device : member.zone},
                    {"deviceName", member.device}, {"connected", false},
                    {"state", QString()}, {"error", QString()}, {"empty", false}};
            }
            groupRows.append(QVariantMap{
                {"rowKey", targetRowKey(member)}, {"kind", QStringLiteral("member")},
                {"groupId", groupId}, {"id", member.device}, {"zone", member.zone},
                {"name", info.value("name")}, {"customName", info.value("customName")},
                {"deviceName", info.value("deviceName")},
                {"connected", info.value("connected", false)},
                {"state", info.value("state")}, {"error", info.value("error")},
                {"empty", info.value("empty", false)},
                {"foldKey", QString()}, {"foldable", false}, {"childCount", 0},
                {"parentFoldKey", foldKey}});
        }
    }
    if (!ungroupedRows.isEmpty()) {
        groupRows.append(QVariantMap{
            {"rowKey", QStringLiteral("section:ungrouped")},
            {"kind", QStringLiteral("section")},
            {"id", QString()}, {"zone", QString()}, {"name", QString()},
            {"foldKey", QString()}, {"foldable", false}, {"childCount", 0},
            {"parentFoldKey", QString()}});
        for (const auto &row : std::as_const(ungroupedRows)) {
            groupRows.append(row);
        }
    }

    // Keep foldable keys from both views so fold state survives view switches.
    m_foldableKeys = foldableKeys;
    if (!entries.isEmpty()) {
        // Forget expanded state once a device rejoins or a group dissolves so a later
        // undo/profile/CLI restore starts folded.
        m_expanded.intersect(m_foldableKeys);
    }
    m_deviceBaseRows = deviceRows;
    m_groupBaseRows = groupRows;
    updateVisiblePlacements();
    updateRows();
    updateHover(m_pointer);
    if (previousHover != hoverName()) {
        emit hoverChanged();
    }
    auto remaining = m_selection;
    remaining.removeIf([&](const Target &t) {
        return !m_placements.contains(t) && !m_membership.contains(t)
            && (selectionCount() > 1 || !t.zone.isEmpty()
            || (m_selectedPlaced && !entries.contains(t.device)));
    });
    if (previousMembership != m_membership) {
        for (const auto &t : m_selection) {
            // A change to another group must not undo the isolation of a member.
            if (m_membership.contains(t) && m_groups.value(m_membership.value(t)).members
                != previousGroups.value(previousMembership.value(t)).members) {
                for (const auto &member : members(t)) {
                    if (!remaining.contains(member)) {
                        remaining.append(member);
                    }
                }
            }
        }
    }
    if (remaining != m_selection || (m_membership.contains(m_selected) && !m_placements.contains(m_selected))) {
        if (remaining.isEmpty() && entries.contains(selected())) {
            setSelected(selected());
            return;
        }
        // Renaming an all-empty group keeps its selection but still updates the inspector.
        if (setSelection(remaining, remaining.contains(m_selected) ? m_selected : remaining.value(0))) {
            return;
        }
    }
    m_selectedPlaced = entries.contains(selected());
    emit changed();
}

void LayoutEditor::setCompact(bool compact)
{
    if (m_compact == compact) {
        return;
    }
    m_compact = compact;
    emit changed();
}

QPointF LayoutEditor::handlePixel(const Placement &p, QPointF local) const
{
    const Placement box = isSingleRing() ? Placement{p.x, p.y, p.width, p.height, 0} : p;
    const bool isRotation = local.x() < 0 || local.x() > 1 || local.y() < 0 || local.y() > 1;
    if (selectedZone().isEmpty() || isRotation) {
        return pixel(Layout::map(box, local));
    }
    // Spread collapsed resize handles on screen without changing the sampled box.
    const auto center = pixel(Layout::map(box, {0.5, 0.5}));
    auto offset = [&](QPointF axis) {
        const auto vector = pixel(Layout::map(box, axis)) - center;
        const double length = std::hypot(vector.x(), vector.y());
        return length > 0 && length < 10 ? vector * (10 / length) : vector;
    };
    return center + offset({local.x(), 0.5}) + offset({0.5, local.y()});
}

QPointF LayoutEditor::ringRotationHandle(const Placement &p) const
{
    const Placement unrotated{p.x, p.y, p.width, p.height, 0};
    const auto centerPx = pixel(Layout::map(unrotated, {0.5, 0.5}));
    // Place the handle outside the unrotated bounding box along the ray through LED 0
    // so it tracks LED 0 and never collides with corner resize handles at 45° multiples.
    const auto handleAt = [&](double theta) -> QPointF {
        const double c = std::cos(theta);
        const double s = std::sin(theta);
        const double tBox = 0.5 / qMax(std::abs(c), std::abs(s));
        const QPointF boxLocal(0.5 + tBox * c, 0.5 + tBox * s);
        const double boxDistPx = QLineF(centerPx, pixel(Layout::map(unrotated, boxLocal))).length();
        const double gap = selectedZone().isEmpty() ? 18.0 : qMax(18.0, 26.0 - boxDistPx);
        const double scale = boxDistPx > 1e-9 ? (boxDistPx + gap) / boxDistPx : 1.3;
        return {0.5 + tBox * scale * c, 0.5 + tBox * scale * s};
    };
    const double theta0 = qDegreesToRadians(p.rotation) - M_PI / 2.0;
    const auto reachable = [&](const QPointF &local) {
        return boundingRect().adjusted(5, 5, -5, -5).contains(pixel(Layout::map(unrotated, local)));
    };
    for (const double offset : {0.0, M_PI, M_PI / 2.0, -M_PI / 2.0}) {
        const QPointF candidate = handleAt(theta0 + offset);
        if (reachable(candidate)) {
            return candidate;
        }
    }
    return handleAt(theta0);
}

QPointF LayoutEditor::rotationHandle(const Placement &p) const
{
    if (isSingleRing()) {
        return ringRotationHandle(p);
    }
    // Keep the handle a usable distance from the resize handles, however thin the box is.
    const double side = QLineF(pixel(Layout::map(p, {0.5, 0})), pixel(Layout::map(p, {0.5, 1}))).length();
    const double gap = selectedZone().isEmpty() ? 18.0 : qMax(18.0, 26.0 - side / 2);
    const double offset = qMax(0.15, gap / qMax(1e-9, side));
    const QPointF above(0.5, -offset);
    const QPointF below(0.5, 1 + offset);
    const auto reachable = [&](const QPointF &local) {
        return boundingRect().adjusted(5, 5, -5, -5).contains(pixel(Layout::map(p, local)));
    };
    return !reachable(above) && reachable(below) ? below : above;
}

QList<QPointF> LayoutEditor::handlesFor(const Placement &p) const
{
    const Placement box = isSingleRing() ? Placement{p.x, p.y, p.width, p.height, 0} : p;
    QList<QPointF> handles{
        {0, 0}, {1, 0}, {1, 1}, {0, 1}, rotationHandle(p)
    };
    // Omit edge-midpoint handles on small boxes so corners remain usable without covering the box.
    const double boxWidth = QLineF(pixel(Layout::map(box, {0, 0.5})), pixel(Layout::map(box, {1, 0.5}))).length();
    const double boxHeight = QLineF(pixel(Layout::map(box, {0.5, 0})), pixel(Layout::map(box, {0.5, 1}))).length();
    if (selectionCount() == 1 && boxWidth >= 56.0) {
        handles.append({0.5, 0});
        handles.append({0.5, 1});
    }
    if (selectionCount() == 1 && boxHeight >= 56.0) {
        handles.append({1, 0.5});
        handles.append({0, 0.5});
    }
    return handles;
}

void LayoutEditor::cycle(int direction)
{
    const auto next = nextTarget(direction, false);
    if (!next.isEmpty()) {
        selectTarget(next);
    }
}

QRectF LayoutEditor::canvasRect() const
{
    return {m_offset.x() * width(), m_offset.y() * height(), m_zoom * width(), m_zoom * height()};
}

QPointF LayoutEditor::pixel(QPointF p) const
{
    return {(p.x() * m_zoom + m_offset.x()) * width(), (p.y() * m_zoom + m_offset.y()) * height()};
}

QPointF LayoutEditor::normalized(QPointF p) const
{
    return (QPointF(p.x() / qMax(1.0, width()), p.y() / qMax(1.0, height())) - m_offset) / m_zoom;
}

void LayoutEditor::setView(double scale, QPointF offset)
{
    // Leave a strip of canvas reachable even after an arbitrarily long pan.
    const auto bound = [scale](double value, double extent) {
        const double strip = qMin(0.5 * scale, 24.0 / qMax(1.0, extent));
        return qBound(strip - scale, value, 1.0 - strip);
    };
    m_offset = {bound(offset.x(), width()), bound(offset.y(), height())};
    m_zoom = scale;
    emit viewChanged();
}

void LayoutEditor::zoomAt(double factor, QPointF point)
{
    if (m_gesture == Gesture::Idle && std::isfinite(factor) && factor > 0) {
        const double scale = qBound(0.125, m_zoom * factor, 16.0);
        setView(scale, m_offset + normalized(point) * (m_zoom - scale));
    }
}

void LayoutEditor::zoom(double factor)
{
    zoomAt(factor, boundingRect().contains(m_pointer) ? m_pointer : boundingRect().center());
}

void LayoutEditor::pan(double dx, double dy)
{
    if ((m_gesture == Gesture::Idle || m_gesture == Gesture::Pan)
        && std::isfinite(dx) && std::isfinite(dy)) {
        setView(m_zoom, m_offset + QPointF(dx / qMax(1.0, width()), dy / qMax(1.0, height())));
    }
}

void LayoutEditor::fit()
{
    if (m_gesture != Gesture::Idle) {
        return;
    }
    QRectF bounds(0, 0, 1, 1);
    for (auto it = m_visible.cbegin(); it != m_visible.cend(); ++it) {
        const auto &p = it.value();
        bounds |= isRing(it.key())
            ? QRectF(p.x, p.y, p.width, p.height)
            : Layout::polygon(p).boundingRect();
    }
    for (const auto &box : m_groupBoxes) {
        bounds |= Layout::polygon(box).boundingRect();
    }
    const double extent = qMax(bounds.width(), bounds.height());
    // A little space around overhanging boxes keeps their corner handles in reach.
    const double scale = extent > 1 ? 0.90 / extent : 1;
    setView(scale, QPointF(0.5, 0.5) - bounds.center() * scale);
}

QString LayoutEditor::deviceName(const Target &id) const
{
    const auto translate = [this](const QString &name) {
        return m_translator ? m_translator->dynamic(name) : name;
    };
    const auto entry = m_entries.value(id.device).toMap();
    const auto name = translate(entry.value("name", id.device).toString());
    const auto custom = entry.value("customZoneNames").toMap().value(id.zone).toString();
    return id.zone.isEmpty() ? name : tr("%1 · %2").arg(name,
        custom.isEmpty() ? translate(m_zoneNames.value(id)) : custom);
}

QList<LayoutEditor::Target> LayoutEditor::hits(QPointF point) const
{
    QList<Target> result;
    const auto local = normalized(point);
    for (const auto &target : Layout::stackingOrder(m_visible, m_order)) {
        const auto &p = m_placements.value(target);
        bool hit = false;
        if (isRing(target)) {
            const double rx = p.width / 2.0;
            const double ry = p.height / 2.0;
            const double dx = rx > 0 ? (local.x() - (p.x + rx)) / rx : 2.0;
            const double dy = ry > 0 ? (local.y() - (p.y + ry)) / ry : 2.0;
            hit = dx * dx + dy * dy <= 1.0;
        } else {
            hit = Layout::polygon(p).containsPoint(local, Qt::OddEvenFill);
        }
        // Even a subpixel zone needs a draggable center.
        if (hit || (!target.zone.isEmpty() && QLineF(point, pixel(Layout::map(p, {0.5, 0.5}))).length() <= 4)) {
            result.prepend(target);
        }
    }
    return result;
}

QString LayoutEditor::hoverName() const
{
    return m_hovered.isEmpty() ? QString() : deviceName(m_hovered);
}

void LayoutEditor::updateHover(QPointF point)
{
    m_pointer = point;
    const auto underPointer = boundingRect().contains(point) && m_gesture == Gesture::Idle
        ? hits(point) : QList<Target>{};
    const auto id = underPointer.contains(m_selected) ? m_selected : underPointer.value(0);
    if (!(m_hovered == id)) {
        m_hovered = id;
        emit hoverChanged();
        update();
    }
}

void LayoutEditor::hoverEnterEvent(QHoverEvent *event)
{
    updateHover(event->position());
}

void LayoutEditor::hoverMoveEvent(QHoverEvent *event)
{
    updateHover(event->position());
}

void LayoutEditor::hoverLeaveEvent(QHoverEvent *)
{
    updateHover({-1, -1});
}

void LayoutEditor::apply(const Placement &p, bool commit)
{
    if (m_client && m_placements.contains(m_selected)) {
        m_client->setPlacement(selected(), Layout::json(p).toVariantMap(), commit, selectedZone());
    }
}

void LayoutEditor::edit(const QString &field, double value)
{
    if (m_gesture == Gesture::Drag || !std::isfinite(value) || !m_client || !m_placements.contains(m_selected)) {
        return;
    }
    if (selectionCount() > 1) {
        if (selectedGroup().isEmpty()) {
            return;
        }
        const auto box = selectionBox();
        const auto items = selectedItems();
        if (field == "rotation") {
            rotateSelection(items, box, std::remainder(value - box.rotation, 360.), false, Rotation::Absolute);
            return;
        }
        // Like a device field, reject a value that would have to be clamped.
        Layout::Items next;
        if (field == "x" || field == "y") {
            const QPointF delta = field == "x" ? QPointF(value - box.x, 0) : QPointF(0, value - box.y);
            next = Layout::moveItems(items, delta, false);
            if (QLineF(Layout::map(items.first(), {.5, .5}) + delta,
                       Layout::map(next.first(), {.5, .5})).length() > 1e-12) {
                return;
            }
        } else if ((field == "width" || field == "height") && value > 0) {
            const double factor = value / (field == "width" ? box.width : box.height);
            next = Layout::scaleItems(items, factor, Layout::map(box, {.5, .5}));
            if (!std::isfinite(factor) || !qFuzzyCompare(next.first().width, items.first().width * factor)) {
                return;
            }
        }
        if (!next.isEmpty() && next != items) {
            m_client->setItems(next, true);
        }
        return;
    }
    auto object = Layout::json(current());
    if (!object.contains(field)) {
        return;
    }
    object.insert(field, value);
    Placement validated;
    if (Layout::placementFromJson(object, &validated, nullptr, !selectedZone().isEmpty())) {
        apply(validated, true);
    }
}

void LayoutEditor::rotateSelection(const Layout::Items &items, const Placement &box, double degrees,
                                   bool snap, Rotation mode)
{
    const auto pivot = Layout::map(box, {.5, .5});
    double applied;
    auto next = Layout::rotateItems(items, degrees, snap, &pivot, &applied);
    // An absolute angle can be reachable in just one direction.
    if (mode == Rotation::Absolute && !qFuzzyCompare(applied, degrees)) {
        const double other = degrees - std::copysign(360., degrees);
        double turned;
        const auto alternative = Layout::rotateItems(items, other, false, &pivot, &turned);
        if (qFuzzyCompare(turned, other)) {
            next = alternative;
            applied = turned;
        }
    }
    if (applied != 0) {
        m_client->setItems(next, mode != Rotation::Drag, wholeGroups(), applied);
    } else if (mode == Rotation::Drag) {
        m_client->setItems({}, false);
    }
}

void LayoutEditor::manipulate(const QString &operation, double x, double y, bool snap)
{
    if (m_gesture == Gesture::Drag || !m_placements.contains(m_selected)
        || !std::isfinite(x) || !std::isfinite(y)) {
        return;
    }
    if (selectionCount() > 1 && m_client) {
        const auto items = selectedItems();
        const auto box = selectionBox();
        if (operation == "move") {
            m_client->setItems(Layout::moveItems(items, {x, y}, snap, &box), true);
        } else if (operation == "rotate") {
            rotateSelection(items, box, x, snap, Rotation::Step);
        } else if (operation == "scale" || operation == "resize") {
            const double factor = operation == "scale" ? x : 1 + (x ? x / box.width : y / box.height);
            m_client->setItems(Layout::scaleItems(items, factor, Layout::map(box, {.5, .5})), true);
        }
        return;
    }
    auto p = current();
    const bool zone = !selectedZone().isEmpty();
    if (operation == "move") {
        p = Layout::move(p, {x, y}, snap, zone);
    } else if (operation == "rotate") {
        p = Layout::rotate(p, x, snap);
    } else if (operation == "scale") {
        p = Layout::scale(p, x, zone);
    } else if (isRing(m_selected)) {
        const double savedRotation = p.rotation;
        p.rotation = 0;
        p = Layout::resize(p, {x == 0 ? 0.0 : 1.0, y == 0 ? 0.0 : 1.0}, {x, y}, false, snap, zone);
        p.rotation = savedRotation;
    } else {
        const double angle = qDegreesToRadians(p.rotation);
        const QPointF delta(x * std::cos(angle) - y * std::sin(angle),
                            x * std::sin(angle) + y * std::cos(angle));
        p = Layout::resize(p, {x == 0 ? 0.0 : 1.0, y == 0 ? 0.0 : 1.0}, delta, false, snap, zone);
    }
    apply(p, true);
}

void LayoutEditor::paint(QPainter *painter)
{
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setClipRect(boundingRect(), Qt::IntersectClip);
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    painter->drawImage(canvasRect(), m_image);
    // A label pinned to the canvas edge can land on the direction arrow.
    QList<QRectF> markers;
    for (const auto &target : std::as_const(m_selection)) {
        if (!isVisibleOnCanvas(target)) {
            continue;
        }
        const auto dots = m_leds.value(target);
        if (!dots.isEmpty() && m_entries.value(target.device).toMap().value("connected", true).toBool()) {
            const auto first = pixel(dots.first());
            markers.append(QRectF(first - QPointF(18, 18), QSizeF(36, 36)));
        }
    }
    auto drawLabel = [&](const QPointF &center, double yOffset, const QString &text,
                         double limit = 200.0, bool zone = false) {
        const QFontMetricsF metrics(painter->font());
        const double maxWidth = qMin(m_compact && !zone ? 160.0 : limit, qMax(40.0, width() - 12.0));
        const QString elided = metrics.elidedText(text, zone ? Qt::ElideMiddle : Qt::ElideRight, maxWidth - 12.0);
        const double textWidth = metrics.horizontalAdvance(elided);
        const double pillWidth = qMin(maxWidth, textWidth + 12.0);
        const double pillHeight = qMax(18.0, metrics.height() + 4.0);
        const double left = qBound(4.0, center.x() - pillWidth / 2.0, qMax(4.0, width() - pillWidth - 4.0));
        const double top = qBound(4.0, center.y() + yOffset, qMax(4.0, height() - pillHeight - 4.0));
        QRectF pill(left, top, pillWidth, pillHeight);
        for (const auto &marker : std::as_const(markers)) {
            if (pill.intersects(marker)) {
                if (marker.bottom() + pillHeight + 6 <= height()) {
                    pill.moveTop(marker.bottom() + 2);
                } else if (marker.top() >= pillHeight + 6) {
                    pill.moveBottom(marker.top() - 2);
                }
            }
        }
        painter->setPen(QPen(QColor(255, 255, 255, 210), 1));
        painter->setBrush(QColor(16, 16, 20, 225));
        painter->drawRoundedRect(pill, 4, 4);
        painter->setPen(Qt::white);
        painter->drawText(pill, Qt::AlignCenter, elided);
    };
    const auto visibleCount = std::count_if(m_selection.cbegin(), m_selection.cend(),
        [this](const Target &target) { return isVisibleOnCanvas(target); });
    const auto selection = selectionBox();
    const auto singleGroup = selectedGroup();
    if (selectionCount() > 1 && visibleCount && singleGroup.isEmpty()) {
        const QRectF rect(pixel({selection.x, selection.y}),
                          pixel({selection.x + selection.width, selection.y + selection.height}));
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(Qt::black, 2));
        painter->drawRect(rect);
        painter->setPen(QPen(Qt::white, 1, Qt::DashLine));
        painter->drawRect(rect);
    }
    auto ids = Layout::stackingOrder(m_visible, m_order);
    // Keep the selection above overlapping boxes while preserving its own stacking order.
    QList<Target> selectedTargets;
    ids.removeIf([&](const Target &target) {
        if (m_selection.contains(target)) {
            selectedTargets.append(target);
            return true;
        }
        return false;
    });
    ids.append(selectedTargets);
    // Draw the group at its top member's stacking position. Partial selections
    // use the normal individual outlines and handles for the isolated items.
    QMap<QString, Target> top;
    QSet<QString> partial;
    const auto whole = wholeGroups();
    for (const auto &target : std::as_const(ids)) {
        const auto group = m_membership.value(target);
        if (!group.isEmpty()) {
            top.insert(group, target);
            if (m_selection.contains(target) && !whole.contains(group)) {
                partial.insert(group);
            }
        }
    }
    QList<QPair<QList<QPointF>, QColor>> firstLeds;
    for (const auto &id : ids) {
        const auto p = m_placements.value(id);
        const bool selected = m_selection.contains(id);
        const auto group = m_membership.value(id);
        const bool grouped = !group.isEmpty() && !partial.contains(group);
        const bool hovered = id == m_hovered;
        const bool identifying = isTargetIdentifying(id);
        const bool ring = isRing(id);
        const auto entry = m_entries.value(id.device).toMap();
        const bool absent = !entry.value("connected", true).toBool();
        QPolygonF polygon;
        QRectF ringRect;
        if (ring) {
            ringRect = QRectF(pixel({p.x, p.y}), pixel({p.x + p.width, p.y + p.height}));
        } else {
            for (const auto &point : Layout::polygon(p)) {
                polygon.append(pixel(point));
            }
        }
        const auto box = ring ? ringRect : polygon.boundingRect();
        if (!selected && !grouped && !identifying && !box.intersects(boundingRect())) {
            continue;
        }
        // Dashes tell a disconnected device apart; fading it would cost the outline its contrast.
        // Dash lengths are in pen widths, so scale them to keep the stacked strokes aligned.
        auto outlinePen = [&](const QColor &color, double width) {
            QPen pen(color, width, Qt::SolidLine, absent ? Qt::FlatCap : Qt::SquareCap, Qt::RoundJoin);
            if (absent) {
                pen.setDashPattern({10.0 / width, 6.0 / width});
            }
            return pen;
        };
        // Steady translucent wash and outer double-ring halo: visually distinct from
        // selection (accent border only) and hover (white border only), and strictly 0 Hz
        // to avoid rapid canvas flashing.
        const auto strokeIdentifyHalo = [&](const QPolygonF &points, bool ellipse, bool active) {
            painter->setBrush(Qt::NoBrush);
            const auto ringStroke = [&](const QColor &color, double width) {
                painter->setPen(QPen(color, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                if (ellipse) {
                    painter->drawEllipse(ringRect);
                } else {
                    painter->drawPolygon(points);
                }
            };
            ringStroke(Qt::black, active ? 12.0 : 9.0);
            ringStroke(Qt::white, active ? 10.0 : 7.0);
        };
        const auto fillIdentifyWash = [&](const QPolygonF &points, bool ellipse) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(255, 255, 255, 76));
            if (ellipse) {
                painter->drawEllipse(ringRect);
            } else {
                painter->drawPolygon(points);
            }
            painter->setBrush(Qt::NoBrush);
        };
        painter->setBrush(Qt::NoBrush);
        if (ring && selected && selectionCount() == 1) {
            // Show the unrotated resize frame and a stem connecting the ring to its rotation handle.
            painter->setPen(QPen(Qt::black, 2));
            painter->drawRect(ringRect);
            painter->setPen(QPen(Qt::white, 1, Qt::DashLine));
            painter->drawRect(ringRect);
            const Placement unrotated{p.x, p.y, p.width, p.height, 0};
            const QPointF handleLocal = ringRotationHandle(p);
            const double stemAngle = std::atan2(handleLocal.y() - 0.5, handleLocal.x() - 0.5);
            const QPointF edgePx = pixel(Layout::map(unrotated,
                {0.5 + 0.5 * std::cos(stemAngle), 0.5 + 0.5 * std::sin(stemAngle)}));
            const QPointF handlePx = handlePixel(p, handleLocal);
            painter->setPen(QPen(Qt::black, 3.5, Qt::SolidLine, Qt::RoundCap));
            painter->drawLine(edgePx, handlePx);
            painter->setPen(QPen(Qt::white, 1.5, Qt::SolidLine, Qt::RoundCap));
            painter->drawLine(edgePx, handlePx);
        }
        // Dark and light strokes keep outlines readable over any effect.
        const auto outline = [&](const QPolygonF &points, bool ellipse, bool active, bool hover) {
            const auto stroke = [&](const QColor &color, double width) {
                painter->setPen(outlinePen(color, width));
                if (ellipse) {
                    painter->drawEllipse(ringRect);
                } else {
                    painter->drawPolygon(points);
                }
            };
            if (active) {
                stroke(Qt::black, 6);
                stroke(Qt::white, 4);
                stroke(m_accent, 2);
            } else {
                if (!ellipse) {
                    painter->setRenderHint(QPainter::Antialiasing, false);
                }
                stroke(Qt::black, hover ? 5 : 3);
                stroke(Qt::white, hover ? 3 : 1);
                painter->setRenderHint(QPainter::Antialiasing);
            }
        };
        if (identifying) {
            fillIdentifyWash(polygon, ring);
            strokeIdentifyHalo(polygon, ring, selected && !grouped);
        }
        if (!grouped || selected || identifying) {
            outline(polygon, ring, selected && !grouped, hovered && !grouped);
        }
        if (grouped && top.value(group) == id) {
            QPolygonF frame;
            for (const auto &point : Layout::polygon(m_groupBoxes.value(group))) {
                frame.append(pixel(point));
            }
            const auto bounds = frame.boundingRect();
            const auto &groupMembers = m_groups.value(group).members;
            const bool groupIdentifying = !groupMembers.isEmpty()
                && std::all_of(groupMembers.cbegin(), groupMembers.cend(), [this](const Target &member) {
                       return !isVisibleOnCanvas(member) || isTargetIdentifying(member);
                   })
                && std::any_of(groupMembers.cbegin(), groupMembers.cend(), [this](const Target &member) {
                       return isVisibleOnCanvas(member) && isTargetIdentifying(member);
                   });
            if (groupIdentifying) {
                strokeIdentifyHalo(frame, false, selected);
            }
            outline(frame, false, selected, m_membership.value(m_hovered) == group);
            if (bounds.intersects(boundingRect())) {
                auto labelBounds = bounds;
                if (group == singleGroup) {
                    labelBounds |= QRectF(handlePixel(selection, rotationHandle(selection)), QSizeF(1, 1));
                }
                const auto center = bounds.intersected(boundingRect()).center();
                const double above = labelBounds.top() - 30;
                const double below = labelBounds.bottom() + 10;
                const double y = above < 4 && below + 26 <= height() ? below : above;
                drawLabel(center, y - center.y(), m_groups.value(group).name);
            }
        }
        const double dotRadius = m_compact ? 3.0 : 4.0;
        if (!absent) {
            const auto dots = m_leds.value(id);
            const auto sampleColor = [&](const QPointF &point) {
                return m_image.isNull() ? QColor(Qt::black)
                    : m_image.pixelColor(qBound(0, int(point.x() * m_image.width()), m_image.width() - 1),
                                         qBound(0, int(point.y() * m_image.height()), m_image.height() - 1));
            };
            // Draw LED 0 last on selected items so dense neighbors cannot cover its marker or arrow.
            const qsizetype startIndex = selected && !dots.isEmpty() ? 1 : 0;
            for (qsizetype i = startIndex; i < dots.size(); ++i) {
                const auto &point = dots.at(i);
                const QPointF dot = pixel(point);
                if (!boundingRect().adjusted(-6, -6, 6, 6).contains(dot)) {
                    continue;
                }
                const QColor color = sampleColor(point);
                painter->setBrush(Qt::NoBrush);
                painter->setPen(QPen(Qt::black, m_compact ? 2.4 : 3.0));
                painter->drawEllipse(dot, dotRadius, dotRadius);
                painter->setPen(QPen(Qt::white, m_compact ? 1.2 : 1.5));
                painter->setBrush(color);
                painter->drawEllipse(dot, dotRadius, dotRadius);
            }
            if (selected && !dots.isEmpty()) {
                firstLeds.append({dots, sampleColor(dots.first())});
            }
        }
        if ((group.isEmpty() || (!grouped && selected)) && (visibleCount <= 1 || !m_compact)
            && (selected ? box.intersects(boundingRect()) : !m_compact && boundingRect().contains(box.center()))) {
            const auto center = box.intersected(boundingRect()).center();
            double yOffset = -22.0;
            if (!id.zone.isEmpty() || m_compact || box.height() < 48 || box.width() < 160
                || m_leds.value(id).size() > 8) {
                auto bounds = box;
                if (selected && selectionCount() == 1) {
                    const auto handle = handlePixel(p, rotationHandle(p));
                    bounds |= QRectF(handle, QSizeF(1, 1));
                }
                const double top = bounds.top() - 26.0;
                const double bottom = bounds.bottom() + 8.0;
                yOffset = (top < 4 && bottom + 26 <= height() ? bottom : top) - center.y();
            }
            // Elide against the unzoomed width so labels keep their screen size.
            const double limit = selected && selectionCount() == 1 ? 200.0 : qBound(64.0, box.width() / m_zoom + 24, 180.0);
            drawLabel(center, yOffset, deviceName(id), limit, !id.zone.isEmpty());
            if (absent) {
                drawLabel(center, yOffset + 24.0, tr("not connected"));
            }
        }
    }
    if (visibleCount) {
        drawHandles(painter, selection);
    }
    for (const auto &led : std::as_const(firstLeds)) {
        drawFirstLed(painter, led.first, led.second);
    }
    if (m_gesture == Gesture::Rectangle) {
        auto fill = m_accent;
        fill.setAlpha(55);
        painter->setBrush(fill);
        painter->setPen(QPen(Qt::white, 1));
        painter->drawRect(QRectF(m_press, m_corner).normalized());
    }
}

void LayoutEditor::drawFirstLed(QPainter *painter, const QList<QPointF> &dots,
                                const QColor &color) const
{
    const QPointF p0 = pixel(dots.first());
    if (!boundingRect().adjusted(-18, -18, 18, 18).contains(p0)) {
        return;
    }
    const double firstRadius = m_compact ? 3.6 : 4.8;
    const double haloRadius = m_compact ? 5.8 : 7.8;

    // Direction arrow toward LED 1 uses high-contrast black casing and white fill
    // so LED order and direction are recognizable without color over any effect.
    if (dots.size() >= 2) {
        const QPointF delta = pixel(dots.at(1)) - p0;
        const double dist = std::hypot(delta.x(), delta.y());
        if (dist >= 1e-3) {
            const QPointF dir = delta / dist;
            const QPointF perp(-dir.y(), dir.x());
            const double baseDist = haloRadius + (m_compact ? 0.8 : 1.2);
            const double arrowLen = m_compact ? 5.0 : 6.5;
            const double halfWidth = m_compact ? 2.8 : 3.8;
            const QPointF tip = p0 + dir * (baseDist + arrowLen);
            const QPointF base = p0 + dir * baseDist;
            const QPolygonF arrow{tip, base + perp * halfWidth, base - perp * halfWidth};
            painter->setBrush(Qt::black);
            painter->setPen(QPen(Qt::black, m_compact ? 2.2 : 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->drawPolygon(arrow);
            painter->setPen(Qt::NoPen);
            painter->setBrush(Qt::white);
            painter->drawPolygon(arrow);
        }
    }

    // Concentric double-ring halo around the enlarged first LED dot.
    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(Qt::black, m_compact ? 2.2 : 3.0));
    painter->drawEllipse(p0, haloRadius, haloRadius);
    painter->setPen(QPen(Qt::white, m_compact ? 1.1 : 1.4));
    painter->drawEllipse(p0, haloRadius, haloRadius);

    painter->setPen(QPen(Qt::black, m_compact ? 2.2 : 2.8));
    painter->drawEllipse(p0, firstRadius, firstRadius);
    painter->setPen(QPen(Qt::white, m_compact ? 1.1 : 1.4));
    painter->setBrush(color);
    painter->drawEllipse(p0, firstRadius, firstRadius);
}

void LayoutEditor::drawHandles(QPainter *painter, const Placement &p) const
{
    painter->setPen(Qt::NoPen);
    const double outer = m_compact ? 4.5 : 6.5;
    const double middle = m_compact ? 3.5 : 5.2;
    const double inner = m_compact ? 2.5 : 3.8;
    for (const auto &local : handlesFor(p)) {
        const QPointF handle = handlePixel(p, local);
        painter->setBrush(Qt::black);
        painter->drawEllipse(handle, outer, outer);
        painter->setBrush(Qt::white);
        painter->drawEllipse(handle, middle, middle);
        painter->setBrush(m_accent);
        painter->drawEllipse(handle, inner, inner);
    }
}

void LayoutEditor::mousePressEvent(QMouseEvent *event)
{
    event->accept();
    if (event->button() == Qt::RightButton) {
        // Identify on press without altering selection, click-cycling, focus or active gestures.
        if (m_gesture == Gesture::Idle) {
            identifyAt(event->position());
        }
        return;
    }
    // The button that started a gesture owns it until its release.
    if (m_gesture != Gesture::Idle) {
        return;
    }
    forceActiveFocus();
    const auto point = event->position();
    m_press = point;
    m_button = event->button();
    m_next = {};
    updateHover(point);
    if (m_button == Qt::MiddleButton || m_spaceHeld) {
        m_gesture = Gesture::Pan;
        m_clicked = {};
        return;
    }
    m_edges = {};
    m_rotating = false;
    const auto hits = this->hits(point);
    const bool single = event->modifiers() & Qt::ControlModifier;
    const bool toggle = event->modifiers() & Qt::ShiftModifier;
    const bool adding = toggle && !hits.isEmpty() && !hits.contains(m_selected);
    if (hasVisibleSelection() && !single && !adding) {
        const auto cur = selectionBox();
        // Keep the center draggable even when the handles of a thin strip overlap.
        const auto center = pixel(Layout::map(cur, {0.5, 0.5}));
        double nearest = qMin(m_compact ? 8.0 : 10.0, QLineF(point, center).length());
        for (const auto &local : handlesFor(cur)) {
            const double distance = QLineF(point, handlePixel(cur, local)).length();
            if (distance < nearest) {
                nearest = distance;
                m_rotating = local.x() < 0 || local.x() > 1 || local.y() < 0 || local.y() > 1;
                m_edges = {local.x() * 2 - 1, local.y() * 2 - 1};
            }
        }
    }
    if (m_edges.isNull()) {
        if (hits.isEmpty()) {
            selectTarget({});
            m_corner = point;
            m_gesture = Gesture::Rectangle;
            return;
        }
        const auto target = hits.contains(m_selected) ? m_selected : hits.first();
        if (single || toggle) {
            selectTarget(target, toggle, single);
            if (!m_selection.contains(target)) {
                return;
            }
        } else if (hits.size() > 1 && hits.contains(m_clicked) && QLineF(m_lastClick, point).length() <= 4) {
            // Defer cycling until release so dragging a lower box keeps the selection.
            m_next = hits[(hits.indexOf(m_clicked) + 1) % hits.size()];
        } else if (!m_selection.contains(target)) {
            selectTarget(target);
        } else {
            // Click to narrow a selection, but keep every member through a drag.
            m_next = target;
        }
    }
    m_start = normalized(point);
    m_gesture = Gesture::Press;
}

void LayoutEditor::mouseMoveEvent(QMouseEvent *event)
{
    if (m_gesture == Gesture::Pan) {
        const auto delta = event->position() - m_press;
        pan(delta.x(), delta.y());
        m_press = event->position();
        return;
    }
    if (m_gesture == Gesture::Rectangle) {
        m_corner = event->position();
        update();
        return;
    }
    if (m_gesture == Gesture::Idle || !hasVisibleSelection() || !m_client) {
        return;
    }
    if (m_gesture == Gesture::Press) {
        if (QLineF(m_press, event->position()).length() < 3) {
            return;
        }
        m_origins = selectedItems();
        m_origin = selectionBox();
        m_client->beginLayoutDrag();
        m_gesture = Gesture::Drag;
        emit changed();
    } else if (!m_client->layoutDragging()) {
        m_gesture = Gesture::Idle;
        m_clicked = {};
        return;
    }
    const bool snap = !(event->modifiers() & Qt::AltModifier);
    const auto point = normalized(event->position());
    Placement p;
    if (m_rotating) {
        const auto center = Layout::map(m_origin, {0.5, 0.5});
        const auto a = m_start - center;
        const auto b = point - center;
        if (selectionCount() > 1) {
            const double angle = std::remainder(qRadiansToDegrees(std::atan2(b.y(), b.x())
                                                - std::atan2(a.y(), a.x())), 360.);
            rotateSelection(m_origins, m_origin, angle, snap, Rotation::Drag);
            return;
        }
        double angle = 0;
        if (isRing(m_selected)) {
            const double w = qMax(1e-9, m_origin.width);
            const double h = qMax(1e-9, m_origin.height);
            angle = std::remainder(qRadiansToDegrees(std::atan2(b.y() / h, b.x() / w)
                                   - std::atan2(a.y() / h, a.x() / w)), 360.);
        } else {
            angle = std::remainder(qRadiansToDegrees(std::atan2(b.y(), b.x())
                                   - std::atan2(a.y(), a.x())), 360.);
        }
        p = Layout::rotate(m_origin, angle, snap);
    } else if (selectionCount() > 1) {
        if (m_edges.isNull()) {
            m_client->setItems(Layout::moveItems(m_origins, point - m_start, snap, &m_origin), false);
        } else {
            m_client->setItems(Layout::resizeItems(m_origins, m_edges, point - m_start, snap, &m_origin), false);
        }
        return;
    } else if (!m_edges.isNull()) {
        if (isRing(m_selected)) {
            Placement unrotated = m_origin;
            unrotated.rotation = 0;
            p = Layout::resize(unrotated, m_edges, point - m_start,
                               event->modifiers() & Qt::ShiftModifier, snap, !selectedZone().isEmpty());
            p.rotation = m_origin.rotation;
        } else {
            p = Layout::resize(m_origin, m_edges, point - m_start,
                               event->modifiers() & Qt::ShiftModifier, snap, !selectedZone().isEmpty());
        }
    } else {
        p = Layout::move(m_origin, point - m_start, snap, !selectedZone().isEmpty());
    }
    apply(p, false);
}

void LayoutEditor::mouseReleaseEvent(QMouseEvent *event)
{
    event->accept();
    if (event->button() != m_button) {
        return;
    }
    const auto gesture = std::exchange(m_gesture, Gesture::Idle);
    if (gesture == Gesture::Drag && m_client) {
        m_client->endLayoutDrag();
        m_clicked = {};
        emit changed();
    } else if (gesture == Gesture::Rectangle) {
        if (QLineF(m_press, event->position()).length() >= 3) {
            const auto rect = QRectF(normalized(m_press), normalized(event->position())).normalized();
            QPolygonF area(rect);
            QList<Target> selection;
            for (auto it = m_visible.cbegin(); it != m_visible.cend(); ++it) {
                bool intersects = false;
                if (isRing(it.key())) {
                    const auto &p = it.value();
                    const double rx = p.width / 2.0;
                    const double ry = p.height / 2.0;
                    const double cx = p.x + rx;
                    const double cy = p.y + ry;
                    const double nx = qBound(rect.left(), cx, rect.right());
                    const double ny = qBound(rect.top(), cy, rect.bottom());
                    const double dx = rx > 0 ? (nx - cx) / rx : 2.0;
                    const double dy = ry > 0 ? (ny - cy) / ry : 2.0;
                    intersects = dx * dx + dy * dy <= 1.0;
                } else {
                    intersects = area.intersects(Layout::polygon(it.value()));
                }
                if (intersects) {
                    for (const auto &member : members(it.key())) {
                        if (!selection.contains(member)) {
                            selection.append(member);
                        }
                    }
                }
            }
            const auto primary = std::find_if(selection.cbegin(), selection.cend(),
                [this](const Target &target) { return isVisibleOnCanvas(target); });
            setSelection(selection, primary == selection.cend() ? Target{} : *primary);
        }
        update();
    } else if (gesture == Gesture::Press) {
        if (isVisibleOnCanvas(m_next)) {
            selectTarget(m_next);
        }
        const auto under = hits(m_press);
        m_clicked = under.contains(m_selected) ? m_selected : under.value(0);
        m_lastClick = m_press;
    }
    updateHover(event->position());
}

void LayoutEditor::mouseDoubleClickEvent(QMouseEvent *event)
{
    event->accept();
    // Qt sends this after the second press, which may have started a pan.
    if (m_gesture != Gesture::Press || event->button() != m_button) {
        return;
    }
    if (m_client && !m_clicked.isEmpty() && m_selection.contains(m_clicked)) {
        resetSelection();
    }
    m_gesture = Gesture::Idle;
    m_clicked = {};
}

void LayoutEditor::wheelEvent(QWheelEvent *event)
{
    const int delta = event->angleDelta().y();
    if (delta == 0 || m_gesture != Gesture::Idle) {
        event->ignore();
        return;
    }
    if (event->modifiers() & Qt::ControlModifier) {
        if (hasVisibleSelection()) {
            manipulate("scale", delta > 0 ? 1.05 : 1 / 1.05, 0, false);
        }
    } else if ((event->modifiers() & Qt::ShiftModifier) && hasVisibleSelection()) {
        manipulate("rotate", delta > 0 ? 15 : -15, 0, false);
    } else {
        zoomAt(std::pow(1.2, delta / 120.0), event->position());
    }
    event->accept();
}

void LayoutEditor::mouseUngrabEvent()
{
    // Qt also releases the grab after a completed click. Keep its cycle position.
    const bool wasDrag = m_gesture == Gesture::Drag;
    if (m_gesture != Gesture::Idle) {
        m_clicked = {};
        update();
    }
    m_gesture = Gesture::Idle;
    if (m_client) {
        m_client->cancelLayoutDrag();
    }
    if (wasDrag) {
        // A drag back to its origin leaves no placement change to refresh the button.
        emit changed();
    }
}

void LayoutEditor::setTextTranslator(Translator *translator)
{
    if (m_translator) {
        disconnect(m_translator, nullptr, this, nullptr);
    }
    m_translator = translator;
    if (translator) {
        connect(translator, &Translator::changed, this, &LayoutEditor::changed);
        connect(translator, &Translator::changed, this, &LayoutEditor::hoverChanged);
    }
    emit changed();
}
