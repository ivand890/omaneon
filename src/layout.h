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
};

class Layout
{
public:
    QMap<QString, Placement> placements;
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &json, Layout *out, QString *error);
    static QJsonObject json(const Placement &p);
    static Placement constrained(Placement p, bool snap = false);
    static QPointF map(const Placement &p, const QPointF &local);
    static QPolygonF polygon(const Placement &p);
    static QPointF ledPoint(const QJsonObject &device, const QJsonObject &led, const Placement &p);
    static QString hit(const QMap<QString, Placement> &placements, const QPointF &point);
    static Placement move(Placement p, QPointF delta, bool snap);
    static Placement resize(Placement p, QPointF edges, QPointF delta, bool aspect, bool snap);
    static Placement scale(Placement p, double factor);
    static Placement rotate(Placement p, double degrees, bool snap);
    Placement placement(const QString &id, const QJsonArray &devices) const;
};
