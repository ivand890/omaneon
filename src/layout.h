#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QPointF>
#include <QPolygonF>
#include <functional>
#include <set>

struct Placement
{
    double x = 0;
    double y = 0;
    double width = 1;
    double height = 1;
    double rotation = 0;
    friend bool operator==(const Placement &a, const Placement &b)
    {
        return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height
            && a.rotation == b.rotation;
    }
};

struct ZoneLayout
{
    bool split = false;
    QMap<QString, Placement> placements;
};

class Layout
{
public:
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
    struct Group {
        QString name;
        QList<Target> members;
        double rotation = 0;
        bool operator==(const Group &other) const
        {
            return name == other.name && members == other.members && rotation == other.rotation;
        }
    };
    using Groups = QMap<QString, Group>;
    using Order = QList<Target>;
    using Hidden = std::set<Target>;
    enum class OrderAction { Front, Forward, Backward, Back };
    using Items = QMap<Target, Placement>;
    using Overlap = std::function<bool(const Target &, const Target &)>;
    using Filter = std::function<bool(const Target &)>;
    static constexpr int MaxGroups = 128;
    static constexpr int MaxGroupSize = 256;
    static constexpr int MaxMembers = 1024;
    static constexpr int MaxOrder = 1024;
    static constexpr int MaxHidden = 1024;
    Groups groups;
    Order order;
    Hidden hidden;
    static QJsonObject targetToJson(const Target &target);
    static bool targetFromJson(const QJsonValue &value, Target *out);
    static QJsonObject groupsToJson(const Groups &groups);
    static bool groupsFromJson(const QJsonValue &value, Groups *out, const Filter &known);
    static void removeMembers(Groups &groups, const Filter &remove);
    bool loadGroups(const QJsonObject &state);
    static QJsonArray orderToJson(const Order &order);
    static bool orderFromJson(const QJsonValue &value, Order *out, const Filter &known);
    static void removeTargets(Order &order, const Filter &remove);
    bool loadOrder(const QJsonObject &state);
    static QJsonArray hiddenToJson(const Hidden &hidden);
    static bool hiddenFromJson(const QJsonValue &value, Hidden *out, const Filter &known);
    static void removeTargets(Hidden &hidden, const Filter &remove);
    bool loadHidden(const QJsonObject &state);
    static bool overlaps(const Placement &a, const Placement &b);
    static Order stackingOrder(const Items &items, const Order &order, bool includeUnavailable = false);
    static Order mergeOrder(const Items &items, Order stack, const Order &next);
    static Order reorder(const Items &items, const Order &order, const QList<Target> &selection,
                         OrderAction action, const Overlap &overlap = {}, const Hidden &hidden = {});
    static Placement bounds(const Items &items, double rotation = 0, const Filter &isRing = {});
    static Items moveItems(Items items, QPointF delta, bool snap, const Placement *referenceBox = nullptr);
    static Items resizeItems(const Items &items, QPointF edges, QPointF delta, bool snap,
                             const Placement *referenceBox = nullptr);
    static Items scaleItems(Items items, double factor, QPointF anchor);
    static Items rotateItems(Items items, double degrees, bool snap,
                             const QPointF *customPivot = nullptr, double *applied = nullptr);
    static Items arrange(const Items &items, const Groups &groups, const Order &participants,
                         const Order &selection = {}, const Filter &isRing = {});
    QMap<QString, Placement> placements;
    QMap<QString, ZoneLayout> zones;
    QJsonObject toJson() const;
    QJsonObject zonesToJson() const;
    static bool placementFromJson(const QJsonObject &object, Placement *out, QString *error,
                                  bool zone = false);
    static bool fromJson(const QJsonObject &json, Layout *out, QString *error);
    // Reads every valid entry; returns false and sets error when it had to skip any.
    static bool zonesFromJson(const QJsonObject &json, QMap<QString, ZoneLayout> *out, QString *error);
    static QJsonObject json(const Placement &p);
    static QJsonObject geometry(const QVariantMap &entry);
    static Placement zonePlacementFromWhole(const QJsonObject &device, const QJsonObject &zone,
                                            const Placement &whole);
    static Placement constrained(Placement p, bool snap = false, bool zone = false);
    static QPointF map(const Placement &p, const QPointF &local);
    static QPolygonF polygon(const Placement &p);
    static QPointF ledPoint(const QJsonObject &device, const QJsonObject &led, const Placement &p);
    static QStringList hits(const QMap<QString, Placement> &placements, const QPointF &point);
    static QString hit(const QMap<QString, Placement> &placements, const QPointF &point);
    static Placement move(Placement p, QPointF delta, bool snap, bool zone = false);
    static Placement resize(Placement p, QPointF edges, QPointF delta, bool aspect, bool snap, bool zone = false);
    static Placement scale(Placement p, double factor, bool zone = false);
    static Placement rotate(Placement p, double degrees, bool snap);
    Placement placement(const QString &id, const QJsonArray &devices) const;
    Placement zonePlacement(const QString &deviceId, const QString &zoneId,
                            const QJsonArray &devices) const;
};
