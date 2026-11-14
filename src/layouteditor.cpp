#include "layouteditor.h"
#include <QCoreApplication>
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
    const auto all = placements();
    for (auto it = all.begin(); it != all.end(); ++it) {
        const bool selected = it.key() == m_selected;
        const auto entry = m_client->layout().value(it.key()).toMap();
        const bool absent = !entry.value("connected", true).toBool();
        QPolygonF polygon;
        for (const auto &point : Layout::polygon(it.value())) {
            polygon.append(pixel(point));
        }
        painter->setOpacity(absent ? 0.55 : 1.0);
        painter->setPen(QPen(selected ? m_accent : QColor(Qt::white), selected ? 3 : 1,
                             absent ? Qt::DashLine : Qt::SolidLine));
        painter->setBrush(Qt::NoBrush);
        painter->drawPolygon(polygon);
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
                painter->setPen(QPen(color.lightnessF() > 0.5 ? Qt::black : Qt::white, 1));
                painter->setBrush(color);
                painter->drawEllipse(pixel(point), 4, 4);
            }
        }
        painter->setPen(Qt::white);
        const auto center = pixel(Layout::map(it.value(), {0.5, 0.5}));
        painter->drawText(QRectF(center.x() - 110, center.y() - 22, 220, 20), Qt::AlignCenter, name);
        if (absent) {
            painter->drawText(QRectF(center.x() - 110, center.y(), 220, 20),
                              Qt::AlignCenter, tr("not connected"));
        }
        if (selected) {
            painter->setPen(QPen(m_accent, 2));
            painter->setBrush(m_accent);
            for (const auto &local : {QPointF(0, 0), QPointF(0.5, 0), QPointF(1, 0),
                                      QPointF(1, 0.5), QPointF(1, 1), QPointF(0.5, 1),
                                      QPointF(0, 1), QPointF(0, 0.5), QPointF(0.5, -0.15)}) {
                painter->drawEllipse(pixel(Layout::map(it.value(), local)), 5, 5);
            }
        }
    }
    painter->setOpacity(1.0);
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
