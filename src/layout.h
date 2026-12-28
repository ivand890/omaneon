#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QPointF>
#include <QPolygonF>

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
