#pragma once
#include "daemonclient.h"
#include "layout.h"
#include "translator.h"
#include <QPointer>
#include <QQuickPaintedItem>
#include <QImage>

class LayoutEditor : public QQuickPaintedItem
{
    Q_OBJECT
    Q_PROPERTY(Translator *textTranslator READ textTranslator WRITE setTextTranslator NOTIFY changed)
    Q_PROPERTY(DaemonClient *client READ client WRITE setClient NOTIFY changed)
    Q_PROPERTY(QString selected READ selected WRITE setSelected NOTIFY selectedChanged)
    Q_PROPERTY(QString selectedZone READ selectedZone NOTIFY selectedChanged)
    Q_PROPERTY(QString selectedName READ selectedName NOTIFY changed)
    Q_PROPERTY(bool split READ split NOTIFY changed)
    Q_PROPERTY(bool canSplit READ canSplit NOTIFY changed)
    Q_PROPERTY(QVariantList rows READ rows NOTIFY rowsChanged)
    Q_PROPERTY(QVariantMap placement READ placement NOTIFY changed)
    Q_PROPERTY(bool absent READ absent NOTIFY changed)
    Q_PROPERTY(QColor accent MEMBER m_accent NOTIFY changed)
    Q_PROPERTY(bool compact READ compact WRITE setCompact NOTIFY changed)
    Q_PROPERTY(QRectF canvasRect READ canvasRect NOTIFY viewChanged)
    Q_PROPERTY(QString hoverName READ hoverName NOTIFY hoverChanged)
    Q_PROPERTY(bool spaceHeld MEMBER m_spaceHeld)
public:
    explicit LayoutEditor(QQuickItem *parent = nullptr);
    Translator *textTranslator() const { return m_translator; }
    void setTextTranslator(Translator *translator);
    DaemonClient *client() const { return m_client; }
    void setClient(DaemonClient *client);
    QString selected() const { return m_selected.device; }
    QString selectedZone() const { return m_selected.zone; }
    QString selectedName() const { return deviceName(m_selected); }
    bool split() const;
    bool canSplit() const { return split() || m_zoned.contains(selected()); }
    QVariantList rows() const { return m_rows; }
    Q_INVOKABLE void select(const QString &id, const QString &zone);
    Q_INVOKABLE void toggleSplit();
    Q_INVOKABLE void resetSelection();
    void setSelected(const QString &id);
    bool compact() const { return m_compact; }
    void setCompact(bool compact);
    QVariantMap placement() const;
    QRectF canvasRect() const;
    QString hoverName() const;
    Q_INVOKABLE void zoom(double factor);
    Q_INVOKABLE void pan(double dx, double dy);
    Q_INVOKABLE void fit();
    bool absent() const { return !placement().value("connected", true).toBool(); }
    Q_INVOKABLE void cycle(int direction);
    Q_INVOKABLE void edit(const QString &field, double value);
    Q_INVOKABLE void manipulate(const QString &operation, double x, double y, bool snap = true);
    void paint(QPainter *painter) override;
signals:
    void changed();
    void selectedChanged();
    void rowsChanged();
    void viewChanged();
    void hoverChanged();
protected:
    void hoverEnterEvent(QHoverEvent *event) override;
    void hoverMoveEvent(QHoverEvent *event) override;
    void hoverLeaveEvent(QHoverEvent *event) override;
    void mouseUngrabEvent() override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
private:
    struct Target {
        QString device;
        QString zone;
        bool isEmpty() const { return device.isEmpty(); }
        bool operator==(const Target &other) const
        {
            return device == other.device && zone == other.zone;
        }
        bool operator<(const Target &other) const
        {
            return device == other.device ? zone < other.zone : device < other.device;
        }
    };
    void selectTarget(const Target &target);
    QList<Target> hits(QPointF point) const;
    Placement current() const;
    void setView(double scale, QPointF offset);
    void zoomAt(double factor, QPointF point);
    void updateHover(QPointF point);
    QString deviceName(const Target &id) const;
    QPointF normalized(QPointF point) const;
    QPointF pixel(QPointF point) const;
    QPointF handlePixel(const Placement &p, QPointF local) const;
    QPointF rotationHandle(const Placement &p) const;
    QList<QPointF> handlesFor(const Placement &p) const;
    void apply(const Placement &p, bool commit);
    void clientChanged();
    QPointer<Translator> m_translator;
    DaemonClient *m_client = nullptr;
    Target m_selected;
    bool m_selectedPlaced = false;
    QColor m_accent = Qt::cyan;
    bool m_compact = false;
    QImage m_image;
    QVariantMap m_entries;
    QVariantList m_devices;
    QVariantList m_rows;
    QSet<QString> m_zoned;
    QMap<Target, QString> m_zoneNames;
    QMap<Target, Placement> m_placements;
    QMap<Target, QList<QPointF>> m_leds;
    double m_zoom = 1;
    QPointF m_offset;
    QPointF m_pointer{-1, -1};
    Target m_hovered;
    bool m_spaceHeld = false;
    enum class Gesture { Idle, Pan, Press, Drag };
    Gesture m_gesture = Gesture::Idle;
    Qt::MouseButton m_button = Qt::NoButton;
    QPointF m_press;
    QPointF m_lastClick;
    Target m_clicked;
    Target m_next;
    Placement m_origin;
    QPointF m_start;
    QPointF m_edges;
    bool m_rotating = false;
};
