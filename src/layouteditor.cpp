#include "layouteditor.h"
#include <QCoreApplication>
#include <QFontMetricsF>
#include <QHoverEvent>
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

LayoutEditor::LayoutEditor(QQuickItem *parent) : QQuickPaintedItem(parent)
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
    setAcceptedMouseButtons(Qt::LeftButton | Qt::MiddleButton);
    setAcceptHoverEvents(true);
    setAntialiasing(true);
    connect(this, &LayoutEditor::changed, this, [this] { update(); });
}

void LayoutEditor::setClient(DaemonClient *client)
{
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
    const auto entry = m_entries.value(selected()).toMap();
    if (selectedZone().isEmpty()) {
        return entry;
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

void LayoutEditor::toggleSplit()
{
    if (m_client && canSplit()) {
        m_client->toggleSplit(selected());
    }
}

void LayoutEditor::resetSelection()
{
    if (m_client && !m_selected.isEmpty()) {
        m_client->resetPlacement(selected(), selectedZone());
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
    if (zone.isEmpty() || m_placements.contains({id, zone})) {
        selectTarget({id, zone});
    }
}

void LayoutEditor::selectTarget(const Target &target)
{
    if (m_selected == target) {
        return;
    }
    // A press or drag holds the previous item's geometry.
    if (m_gesture == Gesture::Press || m_gesture == Gesture::Drag) {
        mouseUngrabEvent();
    }
    m_clicked = {};
    m_selected = target;
    m_selectedPlaced = m_entries.contains(selected());
    updateHover(m_pointer);
    emit selectedChanged();
    emit changed();
}

void LayoutEditor::clientChanged()
{
    if (m_gesture == Gesture::Drag && m_client && !m_client->layoutDragging()) {
        // The client ended the drag, for example to reset the device or apply a profile.
        m_gesture = Gesture::Idle;
        m_clicked = {};
    }
    // Preview frames arrive much more often than layout or device changes. Keep JSON
    // conversion and LED mapping off the paint path.
    const auto entries = m_client ? m_client->layout() : QVariantMap{};
    const auto devices = m_client ? m_client->devices() : QVariantList{};
    if (entries == m_entries && devices == m_devices) {
        return;
    }
    m_entries = entries;
    m_devices = devices;
    m_placements.clear();
    m_leds.clear();
    m_zoneNames.clear();
    m_zoned.clear();
    QVariantList rows;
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
            for (auto z = stored.begin(); z != stored.end(); ++z) {
                zones.append(QJsonObject{{"id", z.key()}, {"name", names.value(z.key(), z.key()).toString()}});
            }
        }
        if (!zones.isEmpty()) {
            m_zoned.insert(id);
        }
        rows.append(QVariantMap{{"id", id}, {"zone", ""}, {"name", entry.value("name", id)},
                                {"connected", connected}, {"state", device.value("state").toString()},
                                {"error", device.value("error").toString()}});
        Placement whole;
        if (!Layout::placementFromJson(Layout::geometry(entry), &whole, nullptr)) {
            continue;
        }
        if (!split) {
            const Target key{id, {}};
            m_placements.insert(key, whole);
            for (const auto &led : device.value("leds").toArray()) {
                m_leds[key].append(Layout::ledPoint(device, led.toObject(), whole));
            }
            continue;
        }
        for (const auto &value : zones) {
            const auto zone = value.toObject();
            const Target key{id, zone.value("id").toString()};
            const auto name = zone.value("name").toString();
            const auto indices = zone.value("leds").toArray();
            // Without the device its LEDs are unknown, but a saved placement still shows.
            const bool empty = indices.isEmpty() && (detailed || !stored.contains(key.zone));
            rows.append(QVariantMap{{"id", id}, {"zone", key.zone}, {"name", name},
                                    {"connected", connected}, {"empty", empty}});
            if (empty) {
                continue;
            }
            const auto seed = Layout::zonePlacementFromWhole(device, zone, whole);
            Placement p = seed;
            if (stored.contains(key.zone) && !Layout::placementFromJson(
                    QJsonObject::fromVariantMap(stored.value(key.zone).toMap()), &p, nullptr, true)) {
                continue;
            }
            m_zoneNames.insert(key, name);
            m_placements.insert(key, p);
            // Mirror sampleZones, including its exact whole-grid path for unmoved zones.
            auto &dots = m_leds[key];
            if (p == seed) {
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
    }
    if (rows != m_rows) {
        m_rows = rows;
        emit rowsChanged();
    }
    updateHover(m_pointer);
    const bool placed = entries.contains(selected());
    if (m_selectedPlaced && !placed) {
        setSelected({});
        return;
    }
    if (!selectedZone().isEmpty() && !m_placements.contains(m_selected)) {
        setSelected(selected());
        return;
    }
    m_selectedPlaced = placed;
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
    if (selectedZone().isEmpty() || local.y() < 0 || local.y() > 1) {
        return pixel(Layout::map(p, local));
    }
    // Spread collapsed resize handles on screen without changing the sampled box.
    const auto center = pixel(Layout::map(p, {0.5, 0.5}));
    auto offset = [&](QPointF axis) {
        const auto vector = pixel(Layout::map(p, axis)) - center;
        const double length = std::hypot(vector.x(), vector.y());
        return length > 0 && length < 10 ? vector * (10 / length) : vector;
    };
    return center + offset({local.x(), 0.5}) + offset({0.5, local.y()});
}

QPointF LayoutEditor::rotationHandle(const Placement &p) const
{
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
    QList<QPointF> handles{
        {0, 0}, {1, 0}, {1, 1}, {0, 1}, rotationHandle(p)
    };
    // Omit edge-midpoint handles on small boxes so corners remain usable without covering the box.
    const double boxWidth = QLineF(pixel(Layout::map(p, {0, 0.5})), pixel(Layout::map(p, {1, 0.5}))).length();
    const double boxHeight = QLineF(pixel(Layout::map(p, {0.5, 0})), pixel(Layout::map(p, {0.5, 1}))).length();
    if (boxWidth >= 56.0) {
        handles.append({0.5, 0});
        handles.append({0.5, 1});
    }
    if (boxHeight >= 56.0) {
        handles.append({1, 0.5});
        handles.append({0, 0.5});
    }
    return handles;
}

void LayoutEditor::cycle(int direction)
{
    if (!m_placements.isEmpty()) {
        auto it = m_placements.lowerBound(m_selected);
        if (direction < 0) {
            if (it == m_placements.begin()) {
                it = m_placements.end();
            }
            --it;
        } else {
            if (it != m_placements.end() && it.key() == m_selected) {
                ++it;
            }
            if (it == m_placements.end()) {
                it = m_placements.begin();
            }
        }
        const auto target = it.key();
        selectTarget(target);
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
    for (const auto &p : std::as_const(m_placements)) {
        bounds |= Layout::polygon(p).boundingRect();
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
    const auto name = translate(m_entries.value(id.device).toMap().value("name", id.device).toString());
    return id.zone.isEmpty() ? name : tr("%1 · %2").arg(name, translate(m_zoneNames.value(id)));
}

QList<LayoutEditor::Target> LayoutEditor::hits(QPointF point) const
{
    QList<Target> result;
    const auto local = normalized(point);
    for (auto it = m_placements.begin(); it != m_placements.end(); ++it) {
        const auto &p = it.value();
        // Even a subpixel zone needs a draggable center.
        if (Layout::polygon(p).containsPoint(local, Qt::OddEvenFill)
            || (!it.key().zone.isEmpty() && QLineF(point, pixel(Layout::map(p, {0.5, 0.5}))).length() <= 4)) {
            result.prepend(it.key());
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
    if (!std::isfinite(value)) {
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

void LayoutEditor::manipulate(const QString &operation, double x, double y, bool snap)
{
    if (!std::isfinite(x) || !std::isfinite(y)) {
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
        const QRectF pill(left, top, pillWidth, pillHeight);
        painter->setPen(QPen(QColor(255, 255, 255, 210), 1));
        painter->setBrush(QColor(16, 16, 20, 225));
        painter->drawRoundedRect(pill, 4, 4);
        painter->setPen(Qt::white);
        painter->drawText(pill, Qt::AlignCenter, elided);
    };
    auto ids = m_placements.keys();
    // Keep the selected handles above overlapping boxes, independent of hit order.
    if (ids.removeOne(m_selected)) {
        ids.append(m_selected);
    }
    for (const auto &id : ids) {
        const auto p = m_placements.value(id);
        const bool selected = id == m_selected;
        const bool hovered = id == m_hovered;
        const auto entry = m_entries.value(id.device).toMap();
        const bool absent = !entry.value("connected", true).toBool();
        QPolygonF polygon;
        for (const auto &point : Layout::polygon(p)) {
            polygon.append(pixel(point));
        }
        const auto box = polygon.boundingRect();
        if (!selected && !box.intersects(boundingRect())) {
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
        painter->setBrush(Qt::NoBrush);
        // Dual dark and light strokes keep outlines readable over black, white, or saturated effects.
        if (selected) {
            painter->setPen(outlinePen(Qt::black, 6.0));
            painter->drawPolygon(polygon);
            painter->setPen(outlinePen(Qt::white, 4.0));
            painter->drawPolygon(polygon);
            painter->setPen(outlinePen(m_accent, 2.0));
            painter->drawPolygon(polygon);
        } else {
            // A crisp single white pixel with a black keyline stays legible on any effect.
            painter->setRenderHint(QPainter::Antialiasing, false);
            painter->setPen(outlinePen(Qt::black, hovered ? 5.0 : 3.0));
            painter->drawPolygon(polygon);
            painter->setPen(outlinePen(Qt::white, hovered ? 3.0 : 1.0));
            painter->drawPolygon(polygon);
            painter->setRenderHint(QPainter::Antialiasing);
        }
        const double dotRadius = m_compact ? 3.0 : 4.0;
        if (!absent) {
            const auto dots = m_leds.value(id);
            for (const auto &point : dots) {
                const QPointF dot = pixel(point);
                if (!boundingRect().adjusted(-6, -6, 6, 6).contains(dot)) {
                    continue;
                }
                const QColor color = m_image.isNull() ? QColor(Qt::black)
                    : m_image.pixelColor(qBound(0, int(point.x() * m_image.width()), m_image.width() - 1),
                                         qBound(0, int(point.y() * m_image.height()), m_image.height() - 1));
                painter->setBrush(Qt::NoBrush);
                painter->setPen(QPen(Qt::black, m_compact ? 2.4 : 3.0));
                painter->drawEllipse(dot, dotRadius, dotRadius);
                painter->setPen(QPen(Qt::white, m_compact ? 1.2 : 1.5));
                painter->setBrush(color);
                painter->drawEllipse(dot, dotRadius, dotRadius);
            }
        }
        if (selected ? box.intersects(boundingRect()) : !m_compact && boundingRect().contains(box.center())) {
            const auto center = box.intersected(boundingRect()).center();
            double yOffset = -22.0;
            if (!id.zone.isEmpty() || m_compact || box.height() < 48 || box.width() < 160
                || m_leds.value(id).size() > 8) {
                auto bounds = box;
                if (selected) {
                    const auto handle = pixel(Layout::map(p, rotationHandle(p)));
                    bounds |= QRectF(handle, QSizeF(1, 1));
                }
                const double top = bounds.top() - 26.0;
                const double bottom = bounds.bottom() + 8.0;
                yOffset = (top < 4 && bottom + 26 <= height() ? bottom : top) - center.y();
            }
            // Elide against the unzoomed width so labels keep their screen size.
            const double limit = selected ? 200.0 : qBound(64.0, box.width() / m_zoom + 24, 180.0);
            drawLabel(center, yOffset, deviceName(id), limit, !id.zone.isEmpty());
            if (absent) {
                drawLabel(center, yOffset + 24.0, tr("not connected"));
            }
        }
        if (selected) {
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
    }
}

void LayoutEditor::mousePressEvent(QMouseEvent *event)
{
    event->accept();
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
    if (m_placements.contains(m_selected)) {
        const auto cur = current();
        // Keep the center draggable even when the handles of a thin strip overlap.
        const auto center = pixel(Layout::map(cur, {0.5, 0.5}));
        double nearest = qMin(m_compact ? 8.0 : 10.0, QLineF(point, center).length());
        for (const auto &local : handlesFor(cur)) {
            const double distance = QLineF(point, handlePixel(cur, local)).length();
            if (distance < nearest) {
                nearest = distance;
                m_rotating = local.y() < 0 || local.y() > 1;
                m_edges = {local.x() * 2 - 1, local.y() * 2 - 1};
            }
        }
    }
    const auto hits = this->hits(point);
    const int index = hits.indexOf(m_selected);
    if (index >= 0 && m_clicked == m_selected && QLineF(m_lastClick, point).length() <= 4) {
        // Defer cycling until release: dragging still moves the selected lower box,
        // and a double click must reset exactly the target of its first click.
        m_next = hits[(index + 1) % hits.size()];
    } else if (m_edges.isNull() && index < 0) {
        selectTarget(hits.value(0));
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
    if (m_gesture == Gesture::Idle || !m_placements.contains(m_selected) || !m_client) {
        return;
    }
    if (m_gesture == Gesture::Press) {
        if (QLineF(m_press, event->position()).length() < 3) {
            return;
        }
        m_origin = current();
        m_client->beginLayoutDrag();
        m_gesture = Gesture::Drag;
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
        p = Layout::rotate(m_origin, qRadiansToDegrees(std::atan2(b.y(), b.x())
                            - std::atan2(a.y(), a.x())), snap);
    } else if (!m_edges.isNull()) {
        p = Layout::resize(m_origin, m_edges, point - m_start,
                            event->modifiers() & Qt::ShiftModifier, snap, !selectedZone().isEmpty());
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
    } else if (gesture == Gesture::Press) {
        if (!m_next.isEmpty() && m_placements.contains(m_next)) {
            selectTarget(m_next);
        }
        m_clicked = m_selected;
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
    if (m_client && !m_clicked.isEmpty() && m_clicked == m_selected) {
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
        if (!m_selected.isEmpty()) {
            manipulate("scale", delta > 0 ? 1.05 : 1 / 1.05, 0, false);
        }
    } else {
        zoomAt(std::pow(1.2, delta / 120.0), event->position());
    }
    event->accept();
}

void LayoutEditor::mouseUngrabEvent()
{
    // Qt also releases the grab after a completed click. Keep its cycle position.
    if (m_gesture != Gesture::Idle) {
        m_clicked = {};
    }
    m_gesture = Gesture::Idle;
    if (m_client) {
        m_client->cancelLayoutDrag();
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
