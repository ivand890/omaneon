#pragma once

#include "layout.h"
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QPointF>
#include <QSizeF>
#include <QString>

struct ShapeSample
{
    QPointF center;
    QPointF u;
    QPointF v;
};

struct Shape
{
    enum class Kind { Line, Ring, Frame, Matrix };
    static constexpr int MaxColumns = 8192;
    static constexpr double CanvasWidth = 320.0;
    static constexpr double CanvasHeight = 200.0;

    Kind kind = Kind::Line;
    int columns = 1;
    bool zigzag = false;
    bool reverse = false;

    bool isDefault() const { return kind == Kind::Line; }

    friend bool operator==(const Shape &a, const Shape &b)
    {
        return a.kind == b.kind && a.columns == b.columns
            && a.zigzag == b.zigzag && a.reverse == b.reverse;
    }
    friend bool operator!=(const Shape &a, const Shape &b) { return !(a == b); }

    QJsonObject toJson() const;
    static bool fromJson(const QJsonValue &value, Shape *out, QString *error = nullptr);
    static QString kindName(Kind kind);
    static QString describe(const Shape &shape);

    // Pure geometry shared by the sampler and the window's LED dots so they cannot diverge.
    // Normalized centers and footprint half-axes. Frames can extend past the canvas.
    static QList<ShapeSample> samples(const Shape &shape, int ledCount,
                                      const Placement &placement,
                                      QSizeF canvasSize = {CanvasWidth, CanvasHeight});

    // Adjusts a placement around its center so a ring is round on the 320 x 200 canvas,
    // whatever its rotation: for a ring, rotation only chooses where LED 0 sits.
    static Placement roundPlacement(Placement placement, bool zone = false,
                                    QSizeF canvasSize = {CanvasWidth, CanvasHeight});
};
