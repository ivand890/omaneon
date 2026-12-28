#include "layouteditor.h"
#include <QCoreApplication>
#include <QFontMetricsF>
#include <QMouseEvent>
#include <QPainter>
#include <QQmlEngine>
#include <QtMath>
#include <cmath>

static void registerLayoutEditor()
{
    qmlRegisterType<LayoutEditor>("Omaneon", 1, 0, "LayoutEditor");
}
Q_COREAPP_STARTUP_FUNCTION(registerLayoutEditor)

LayoutEditor::LayoutEditor(QQuickItem *parent) : QQuickPaintedItem(parent)
{
    const auto cancel = [this] {
        if (m_client && (!isVisible() || !isEnabled())) {
            m_client->cancelLayoutDrag();
        }
    };
    connect(this, &QQuickItem::visibleChanged, this, cancel);
    connect(this, &QQuickItem::enabledChanged, this, cancel);
    setAcceptedMouseButtons(Qt::LeftButton);
    setAcceptHoverEvents(true);
    setAntialiasing(true);
    connect(this, &LayoutEditor::changed, this, [this] { update(); });
}

void LayoutEditor::setClient(DaemonClient *client)
{
    if (m_client) {
        disconnect(m_client, nullptr, this, nullptr);
    }
    m_client = client;
    if (client) {
        connect(client, &DaemonClient::changed, this, &LayoutEditor::changed);
        connect(client, &DaemonClient::previewChanged, this, [this] {
            const auto data = m_client->preview().section(',', 1).toLatin1();
            m_image.loadFromData(QByteArray::fromBase64(data));
            update();
        });
    }
    emit changed();
}

QVariantMap LayoutEditor::placement() const
{
    return m_client ? m_client->layout().value(m_selected).toMap() : QVariantMap{};
}

Placement LayoutEditor::current() const
{
    const auto p = placement();
    return {p.value("x").toDouble(), p.value("y").toDouble(), p.value("width", 1).toDouble(),
            p.value("height", 1).toDouble(), p.value("rotation").toDouble()};
}

QMap<QString, Placement> LayoutEditor::placements() const
{
    QMap<QString, Placement> result;
    if (!m_client) {
        return result;
    }
    const auto all = m_client->layout();
    for (auto it = all.begin(); it != all.end(); ++it) {
        auto object = QJsonObject::fromVariantMap(it.value().toMap());
        object.remove("automatic");
        object.remove("name");
        object.remove("connected");
        Layout layout;
        QString error;
        if (Layout::fromJson({{it.key(), object}}, &layout, &error)) {
            result.insert(it.key(), layout.placements.value(it.key()));
        }
    }
    return result;
}

void LayoutEditor::setSelected(const QString &id)
{
    m_selected = id;
    emit changed();
}

void LayoutEditor::cycle(int direction)
{
    const auto ids = placements().keys();
    if (!ids.isEmpty()) {
        int index = ids.indexOf(m_selected);
        setSelected(ids[(index + direction + ids.size()) % ids.size()]);
    }
}

QPointF LayoutEditor::pixel(QPointF p) const
{
    return {p.x() * width(), p.y() * height()};
}

QPointF LayoutEditor::normalized(QPointF p) const
{
    return {p.x() / qMax(1.0, width()), p.y() / qMax(1.0, height())};
}

void LayoutEditor::apply(const Placement &p, bool commit)
{
    if (m_client && !m_selected.isEmpty()) {
        m_client->setPlacement(m_selected, Layout::json(p).toVariantMap(), commit);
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
    Layout validated;
    QString error;
    if (Layout::fromJson({{m_selected, object}}, &validated, &error)) {
        apply(validated.placements.value(m_selected), true);
    }
}

void LayoutEditor::manipulate(const QString &operation, double x, double y, bool snap)
{
    if (!std::isfinite(x) || !std::isfinite(y)) {
        return;
    }
    auto p = current();
    if (operation == "move") {
        p = Layout::move(p, {x, y}, snap);
    } else if (operation == "rotate") {
        p = Layout::rotate(p, x, snap);
    } else if (operation == "scale") {
        p = Layout::scale(p, x);
    } else {
        const double angle = qDegreesToRadians(p.rotation);
        const QPointF delta(x * std::cos(angle) - y * std::sin(angle),
                            x * std::sin(angle) + y * std::cos(angle));
        p = Layout::resize(p, {x == 0 ? 0.0 : 1.0, y == 0 ? 0.0 : 1.0}, delta, false, snap);
    }
    apply(p, true);
}

void LayoutEditor::paint(QPainter *painter)
{
    painter->setRenderHint(QPainter::Antialiasing);
    painter->drawImage(boundingRect(), m_image);
    auto drawLabel = [&](const QRectF &box, const QString &text) {
        const QFontMetricsF metrics(painter->font());
        const QString elided = metrics.elidedText(text, Qt::ElideRight, box.width() - 12);
        const QRectF tight = metrics.boundingRect(box, Qt::AlignCenter, elided);
        const QRectF pill = tight.adjusted(-6, -2, 6, 2);
        painter->setPen(QPen(QColor(255, 255, 255, 210), 1));
        painter->setBrush(QColor(16, 16, 20, 225));
        painter->drawRoundedRect(pill, 4, 4);
        painter->setPen(Qt::white);
        painter->drawText(box, Qt::AlignCenter, elided);
    };
    const auto all = placements();
    for (auto it = all.begin(); it != all.end(); ++it) {
        const bool selected = it.key() == m_selected;
        const auto entry = m_client->layout().value(it.key()).toMap();
        const bool absent = !entry.value("connected", true).toBool();
        QPolygonF polygon;
        for (const auto &point : Layout::polygon(it.value())) {
            polygon.append(pixel(point));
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
            painter->setPen(outlinePen(Qt::black, 4.5));
            painter->drawPolygon(polygon);
            painter->setPen(outlinePen(Qt::white, 2.0));
            painter->drawPolygon(polygon);
        }
        const auto sourceName = entry.value("name", it.key()).toString();
        QString name = m_translator ? m_translator->dynamic(sourceName) : sourceName;
        for (const auto &value : absent ? QVariantList{} : m_client->devices()) {
            const auto device = QJsonObject::fromVariantMap(value.toMap());
            if (device.value("id") != it.key()) {
                continue;
            }
            const auto source = device.value("name").toString();
            name = m_translator ? m_translator->dynamic(source) : source;
            for (const auto &led : device.value("leds").toArray()) {
                const auto point = Layout::ledPoint(device, led.toObject(), it.value());
                const QColor color = m_image.isNull() ? QColor(Qt::black)
                    : m_image.pixelColor(qBound(0, int(point.x() * m_image.width()), m_image.width() - 1),
                                         qBound(0, int(point.y() * m_image.height()), m_image.height() - 1));
                const QPointF dot = pixel(point);
                painter->setBrush(Qt::NoBrush);
                painter->setPen(QPen(Qt::black, 3));
                painter->drawEllipse(dot, 4, 4);
                painter->setPen(QPen(Qt::white, 1.5));
                painter->setBrush(color);
                painter->drawEllipse(dot, 4, 4);
            }
        }
        const auto center = pixel(Layout::map(it.value(), {0.5, 0.5}));
        drawLabel(QRectF(center.x() - 110, center.y() - 22, 220, 20), name);
        if (absent) {
            drawLabel(QRectF(center.x() - 110, center.y() + 2, 220, 20), tr("not connected"));
        }
        if (selected) {
            painter->setPen(Qt::NoPen);
            for (const auto &local : {QPointF(0, 0), QPointF(0.5, 0), QPointF(1, 0),
                                      QPointF(1, 0.5), QPointF(1, 1), QPointF(0.5, 1),
                                      QPointF(0, 1), QPointF(0, 0.5), QPointF(0.5, -0.15)}) {
                const QPointF handle = pixel(Layout::map(it.value(), local));
                painter->setBrush(Qt::black);
                painter->drawEllipse(handle, 6.5, 6.5);
                painter->setBrush(Qt::white);
                painter->drawEllipse(handle, 5.2, 5.2);
                painter->setBrush(m_accent);
                painter->drawEllipse(handle, 3.8, 3.8);
            }
        }
    }
}

void LayoutEditor::mousePressEvent(QMouseEvent *event)
{
    forceActiveFocus();
    const auto point = event->position();
    m_edges = {};
    m_rotating = false;
    bool handle = false;
    if (!m_selected.isEmpty()) {
        for (const auto &local : {QPointF(0, 0), QPointF(0.5, 0), QPointF(1, 0),
                                  QPointF(1, 0.5), QPointF(1, 1), QPointF(0.5, 1),
                                  QPointF(0, 1), QPointF(0, 0.5), QPointF(0.5, -0.15)}) {
            if (QLineF(point, pixel(Layout::map(current(), local))).length() < 10) {
                handle = true;
                m_rotating = local.y() < 0;
                m_edges = {local.x() * 2 - 1, local.y() * 2 - 1};
                break;
            }
        }
    }
    if (!handle) {
        setSelected(Layout::hit(placements(), normalized(point)));
    }
    m_start = normalized(point);
    m_origin = current();
    if (m_client && !m_selected.isEmpty()) {
        m_client->beginLayoutDrag();
    }
    event->accept();
}

void LayoutEditor::mouseMoveEvent(QMouseEvent *event)
{
    if (m_selected.isEmpty()) {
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
                            event->modifiers() & Qt::ShiftModifier, snap);
    } else {
        p = Layout::move(m_origin, point - m_start, snap);
    }
    apply(p, false);
}

void LayoutEditor::mouseReleaseEvent(QMouseEvent *event)
{
    if (m_client) {
        m_client->endLayoutDrag();
    }
    event->accept();
}

void LayoutEditor::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (m_client && !m_selected.isEmpty()) {
        m_client->resetPlacement(m_selected);
    }
    event->accept();
}

void LayoutEditor::wheelEvent(QWheelEvent *event)
{
    if (!m_selected.isEmpty() && Layout::polygon(current()).containsPoint(
            normalized(event->position()), Qt::OddEvenFill)) {
        manipulate("scale", event->angleDelta().y() > 0 ? 1.05 : 1 / 1.05, 0, false);
        event->accept();
    } else {
        event->ignore();
    }
}

void LayoutEditor::mouseUngrabEvent()
{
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
    }
    emit changed();
}
