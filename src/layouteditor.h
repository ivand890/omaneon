#pragma once
#include "daemonclient.h"
#include "layout.h"
#include "shape.h"
#include "translator.h"
#include <QAbstractItemModel>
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
    Q_PROPERTY(QString customZoneName READ customZoneName NOTIFY changed)
    Q_PROPERTY(QString pluginZoneName READ pluginZoneName NOTIFY changed)
    Q_PROPERTY(QString selectedName READ selectedName NOTIFY changed)
    Q_PROPERTY(int selectionCount READ selectionCount NOTIFY selectedChanged)
    Q_PROPERTY(QString groupName READ groupName NOTIFY changed)
    Q_PROPERTY(bool addingToGroup READ addingToGroup NOTIFY changed)
    Q_PROPERTY(bool canGroup READ canGroup NOTIFY changed)
    Q_PROPERTY(bool canUngroup READ canUngroup NOTIFY changed)
    Q_PROPERTY(bool canBringToFront READ canBringToFront NOTIFY changed)
    Q_PROPERTY(bool canBringForward READ canBringForward NOTIFY changed)
    Q_PROPERTY(bool canSendBackward READ canSendBackward NOTIFY changed)
    Q_PROPERTY(bool canSendToBack READ canSendToBack NOTIFY changed)
    Q_PROPERTY(bool hasHidden READ hasHidden NOTIFY changed)
    Q_PROPERTY(bool canToggleVisibility READ canToggleVisibility NOTIFY changed)
    Q_PROPERTY(bool selectionAllHidden READ selectionAllHidden NOTIFY changed)
    Q_PROPERTY(bool selectionAnyHidden READ selectionAnyHidden NOTIFY changed)
    Q_PROPERTY(bool canArrange READ canArrange NOTIFY changed)
    Q_PROPERTY(bool canIdentify READ canIdentify NOTIFY changed)
    Q_PROPERTY(bool selectionIdentifying READ selectionIdentifying NOTIFY changed)
    Q_PROPERTY(bool hasCopiedSize READ hasCopiedSize NOTIFY changed)
    Q_PROPERTY(bool canCopySize READ canCopySize NOTIFY changed)
    Q_PROPERTY(bool canPasteSize READ canPasteSize NOTIFY changed)
    Q_PROPERTY(bool canPasteShape READ canPasteShape NOTIFY changed)
    Q_PROPERTY(bool split READ split NOTIFY changed)
    Q_PROPERTY(bool canSplit READ canSplit NOTIFY changed)
    Q_PROPERTY(bool canShape READ canShape NOTIFY changed)
    Q_PROPERTY(bool unsplitZoned READ unsplitZoned NOTIFY changed)
    Q_PROPERTY(QVariantMap shape READ shape NOTIFY changed)
    Q_PROPERTY(QVariantList rows READ rows NOTIFY rowsChanged)
    Q_PROPERTY(QAbstractItemModel *rowModel READ rowModel CONSTANT)
    Q_PROPERTY(QString listView READ listView WRITE setListView NOTIFY listViewChanged)
    Q_PROPERTY(int deviceCount READ deviceCount NOTIFY changed)
    Q_PROPERTY(int groupCount READ groupCount NOTIFY changed)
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
    QString customZoneName() const;
    QString pluginZoneName() const { return m_zoneNames.value(m_selected); }
    Q_INVOKABLE void renameZone(const QString &name);
    QString selectedName() const { return deviceName(m_selected); }
    bool split() const;
    bool canSplit() const { return selectionCount() == 1 && (split() || m_zoned.contains(selected())); }
    bool canShape() const;
    bool unsplitZoned() const;
    QVariantMap shape() const;
    Q_INVOKABLE void setShapeKind(const QString &kind);
    Q_INVOKABLE void setShapeOption(const QString &option, const QVariant &value);
    int selectionCount() const { return m_selection.size(); }
    QString groupName() const;
    bool addingToGroup() const { return !groupToExtend().isEmpty(); }
    bool canGroup() const;
    bool canUngroup() const;
    Q_INVOKABLE void group();
    Q_INVOKABLE void ungroup();
    bool canBringToFront() const;
    bool canBringForward() const;
    bool canSendBackward() const;
    bool canSendToBack() const;
    Q_INVOKABLE void bringToFront();
    Q_INVOKABLE void bringForward();
    Q_INVOKABLE void sendBackward();
    Q_INVOKABLE void sendToBack();
    bool hasHidden() const { return !m_hidden.empty(); }
    bool canToggleVisibility() const;
    bool selectionAllHidden() const;
    bool selectionAnyHidden() const;
    Q_INVOKABLE void toggleSelectionVisibility();
    Q_INVOKABLE void setSelectionHidden(bool hidden);
    Q_INVOKABLE void toggleRowVisibility(const QString &rowKey);
    Q_INVOKABLE void showAll();
    bool canArrange() const;
    Q_INVOKABLE void arrange();
    bool canIdentify() const;
    bool selectionIdentifying() const;
    Q_INVOKABLE void identifySelection();
    Q_INVOKABLE void identify(const QString &id, const QString &zone);
    Q_INVOKABLE void identifyMember(const QString &id, const QString &zone);
    Q_INVOKABLE void identifyGroup(const QString &groupId);
    bool hasCopiedSize() const { return m_copied.has_value(); }
    bool canCopySize() const;
    bool canPasteSize() const;
    bool canPasteShape() const;
    Q_INVOKABLE void copySize();
    Q_INVOKABLE void pasteSize(bool withShape = false);
    Q_INVOKABLE void renameGroup(const QString &name);
    Q_INVOKABLE void isolate();
    Q_INVOKABLE void extend(bool skip);
    QVariantList rows() const { return m_rows; }
    QAbstractItemModel *rowModel() const;
    QString listView() const { return m_listView; }
    void setListView(const QString &view);
    int deviceCount() const { return m_entries.size(); }
    int groupCount() const { return m_groups.size(); }
    Q_INVOKABLE bool isFolded(const QString &key) const;
    Q_INVOKABLE void setFolded(const QString &key, bool folded);
    Q_INVOKABLE void toggleFolded(const QString &key);
    Q_INVOKABLE void select(const QString &id, const QString &zone);
    Q_INVOKABLE void selectMember(const QString &id, const QString &zone);
    Q_INVOKABLE void selectGroup(const QString &groupId);
    Q_INVOKABLE QString selectedRowKey() const;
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
    void listViewChanged();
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
    friend class ShapeTests;
    friend class GroupTests;
    friend class IdentifyTests;
    friend class CopySizeTests;
    using Target = Layout::Target;
    class RowModel;
    static QString deviceFoldKey(const QString &id);
    static QString groupFoldKey(const QString &id);
    static QString targetRowKey(const Target &target);
    bool isWholeGroupSelected(const QString &groupId, const QList<Target> &selection) const;
    QString selectedGroup() const;
    QStringList wholeGroups() const;
    QString groupToExtend() const;
    Target nextTarget(int direction, bool unselected) const;
    void unfoldForTarget(const Target &target);
    void selectTarget(const Target &target, bool toggle = false, bool single = false);
    bool setSelection(QList<Target> targets, Target primary);
    void updateRows();
    QList<Target> members(const Target &target) const;
    bool isHidden(const Target &target) const { return m_hidden.count(target) > 0; }
    bool isVisibleOnCanvas(const Target &target) const { return m_visible.contains(target); }
    void updateVisiblePlacements();
    Layout::Items visibleSelectedItems() const;
    bool hasVisibleSelection() const;
    QList<Target> visibilityTargetsForSelection() const;
    void applyVisibility(const QList<Target> &targets, std::optional<bool> hide = {});
    Layout::Items selectedItems() const;
    enum class Rotation { Drag, Step, Absolute };
    void rotateSelection(const Layout::Items &items, const Placement &box, double degrees, bool snap, Rotation mode);
    Shape shapeFor(const Target &target) const;
    bool canShapeTarget(const Target &target) const;
    bool isRing(const Target &target) const;
    bool isSingleRing() const;
    int defaultMatrixColumns(const Target &target) const;
    Placement selectionBox() const;
    void drawHandles(QPainter *painter, const Placement &box) const;
    void drawFirstLed(QPainter *painter, const QList<QPointF> &dots, const QColor &color) const;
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
    QPointF ringRotationHandle(const Placement &p) const;
    QList<QPointF> handlesFor(const Placement &p) const;
    void apply(const Placement &p, bool commit);
    Layout::Order reordered(Layout::OrderAction action) const;
    bool canReorder(Layout::OrderAction action) const;
    void reorder(Layout::OrderAction action);
    Layout::Items arrangeChanges() const;
    mutable std::optional<Layout::Items> m_arrangeChanges;
    static QList<Target> normalizeIdentifyTargets(const QList<Target> &raw);
    QList<Target> knownIdentifyTargets(const QList<Target> &targets, bool runningOnly = false) const;
    bool isTargetIdentifying(const Target &target) const;
    bool isIdentifyingTargets(const QList<Target> &raw) const;
    void identifyTargets(const QList<Target> &raw);
    void identifyAt(QPointF point);
    struct CopiedStyle {
        double width = 0;
        double height = 0;
        double rotation = 0;
        std::optional<Shape> shape;
    };
    struct PastePlan {
        bool valid = false;
        bool hasShapeTarget = false;
        Layout::Items placements;
        QMap<Target, Shape> shapes;
    };
    PastePlan buildPastePlan(bool withShape) const;
    std::optional<CopiedStyle> m_copied;
    void clientChanged();
    QPointer<Translator> m_translator;
    DaemonClient *m_client = nullptr;
    Target m_selected;
    QList<Target> m_selection;
    Layout::Groups m_groups;
    Layout::Order m_order;
    Layout::Hidden m_hidden;
    QList<Target> m_identifyTargets;
    bool m_connected = false;
    QMap<Target, QString> m_membership;
    QVariantList m_deviceBaseRows;
    QVariantList m_groupBaseRows;
    QString m_listView = QStringLiteral("devices");
    bool m_selectedPlaced = false;
    QColor m_accent = Qt::cyan;
    bool m_compact = false;
    QImage m_image;
    QVariantMap m_entries;
    QVariantList m_devices;
    QVariantList m_rows;
    RowModel *m_rowModel = nullptr;
    QSet<QString> m_expanded;
    QSet<QString> m_foldableKeys;
    QSet<QString> m_zoned;
    QSet<QString> m_shapeZoned;
    QMap<Target, Shape> m_shapes;
    QMap<Target, QString> m_zoneNames;
    Layout::Items m_placements, m_visible;
    QMap<QString, Placement> m_groupBoxes;
    QHash<QString, QList<Target>> m_rowTargets;
    Layout::Items m_inactive;
    QMap<Target, QList<QPointF>> m_leds;
    double m_zoom = 1;
    QPointF m_offset;
    QPointF m_pointer{-1, -1};
    Target m_hovered;
    bool m_spaceHeld = false;
    enum class Gesture { Idle, Pan, Rectangle, Press, Drag };
    Gesture m_gesture = Gesture::Idle;
    Qt::MouseButton m_button = Qt::NoButton;
    QPointF m_press;
    QPointF m_lastClick;
    Target m_clicked;
    Target m_next;
    Placement m_origin;
    Layout::Items m_origins;
    QPointF m_corner;
    QPointF m_start;
    QPointF m_edges;
    bool m_rotating = false;
};
