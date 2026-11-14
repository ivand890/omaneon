#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QPointF>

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
    Placement placement(const QString &id, const QJsonArray &devices) const;
};
