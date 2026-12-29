#include "shape.h"
#include <QCoreApplication>
#include <QObject>
#include <QtMath>
#include <cmath>

QString Shape::kindName(Kind kind)
{
    switch (kind) {
    case Kind::Line:
        return QStringLiteral("line");
    case Kind::Ring:
        return QStringLiteral("ring");
    case Kind::Frame:
        return QStringLiteral("frame");
    case Kind::Matrix:
        return QStringLiteral("matrix");
    }
    return QStringLiteral("line");
}

QJsonObject Shape::toJson() const
{
    switch (kind) {
    case Kind::Line:
        return {{"type", QStringLiteral("line")}};
    case Kind::Ring:
        return {{"type", QStringLiteral("ring")}, {"reverse", reverse}};
    case Kind::Frame:
        return {{"type", QStringLiteral("frame")}, {"reverse", reverse}};
    case Kind::Matrix:
        return {{"type", QStringLiteral("matrix")}, {"columns", columns},
                {"zigzag", zigzag}, {"reverse", reverse}};
    }
    return {{"type", QStringLiteral("line")}};
}

bool Shape::fromJson(const QJsonValue &value, Shape *out, QString *error)
{
    const auto fail = [&](const QString &message) {
        if (error) {
            *error = message;
        }
        return false;
    };
    if (!value.isObject()) {
        return fail(QObject::tr("Shape must be an object."));
    }
    const auto object = value.toObject();
    const auto typeValue = object.value("type");
    if (!typeValue.isString()) {
        return fail(QObject::tr("Shape requires a type."));
    }
    const auto type = typeValue.toString();
    Shape candidate;
    if (type == "line") {
        if (object.size() != 1) {
            return fail(QObject::tr("Line shape does not accept options."));
        }
        candidate.kind = Kind::Line;
    } else if (type == "ring" || type == "frame") {
        candidate.kind = type == "ring" ? Kind::Ring : Kind::Frame;
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (it.key() == "type") {
                continue;
            }
            if (it.key() == "reverse") {
                if (!it.value().isBool()) {
                    return fail(QObject::tr("Shape reverse must be a boolean."));
                }
                candidate.reverse = it.value().toBool();
            } else {
                return fail(QObject::tr("Unsupported option for %1 shape: %2").arg(type, it.key()));
            }
        }
    } else if (type == "matrix") {
        candidate.kind = Kind::Matrix;
        if (!object.contains("columns")) {
            return fail(QObject::tr("Matrix shape requires columns."));
        }
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (it.key() == "type") {
                continue;
            }
            if (it.key() == "columns") {
                const double raw = it.value().toDouble();
                if (!it.value().isDouble() || !std::isfinite(raw) || std::floor(raw) != raw
                    || raw < 1 || raw > MaxColumns) {
                    return fail(QObject::tr("Matrix columns must be an integer from 1 to %1.")
                                    .arg(MaxColumns));
                }
                candidate.columns = int(raw);
            } else if (it.key() == "zigzag") {
                if (!it.value().isBool()) {
                    return fail(QObject::tr("Shape zigzag must be a boolean."));
                }
                candidate.zigzag = it.value().toBool();
            } else if (it.key() == "reverse") {
                if (!it.value().isBool()) {
                    return fail(QObject::tr("Shape reverse must be a boolean."));
                }
                candidate.reverse = it.value().toBool();
            } else {
                return fail(QObject::tr("Unsupported option for matrix shape: %1").arg(it.key()));
            }
        }
    } else {
        return fail(QObject::tr("Unknown shape: %1. Use line, ring, frame or matrix.").arg(type));
    }
    if (out) {
        *out = candidate;
    }
    return true;
}

QString Shape::describe(const Shape &shape)
{
    QStringList options;
    if (shape.kind == Kind::Matrix) {
        options.append(QCoreApplication::translate("Cli", "columns=%1").arg(shape.columns));
        if (shape.zigzag) {
            options.append(QCoreApplication::translate("Cli", "zigzag"));
        }
    }
    if (shape.kind != Kind::Line && shape.reverse) {
        options.append(QCoreApplication::translate("Cli", "reverse"));
    }
    const QString name = kindName(shape.kind);
    return options.isEmpty() ? name : QStringLiteral("%1 (%2)").arg(name, options.join(", "));
}

QList<ShapeSample> Shape::samples(const Shape &shape, int ledCount,
                                  const Placement &placement, QSizeF canvasSize)
{
    if (ledCount <= 0) {
        return {};
    }
    const double canvasW = canvasSize.width() > 0 ? canvasSize.width() : CanvasWidth;
    const double canvasH = canvasSize.height() > 0 ? canvasSize.height() : CanvasHeight;
    const double angle = qDegreesToRadians(placement.rotation);
    const double cosA = std::cos(angle);
    const double sinA = std::sin(angle);
    const double cx = placement.x + placement.width / 2.0;
    const double cy = placement.y + placement.height / 2.0;

    const auto makeSample = [&](double lx, double ly, double hw, double hh) -> ShapeSample {
        const double x = (lx - 0.5) * placement.width;
        const double y = (ly - 0.5) * placement.height;
        QPointF center(cx + x * cosA - y * sinA, cy + x * sinA + y * cosA);
        // Clamping individual frame LEDs can fold a whole edge onto one point.
        // Let the sampler clip their footprints instead.
        if (shape.kind != Kind::Frame || ledCount == 1) {
            center = {qBound(0.0, center.x(), 1.0), qBound(0.0, center.y(), 1.0)};
        }
        return {
            center,
            {cosA * placement.width * hw, sinA * placement.width * hw},
            {-sinA * placement.height * hh, cosA * placement.height * hh}
        };
    };

    if (ledCount == 1) {
        return {makeSample(0.5, 0.5, 0.5, 0.5)};
    }

    QList<ShapeSample> result;
    result.reserve(ledCount);

    switch (shape.kind) {
    case Kind::Line: {
        const double hw = 0.5 / ledCount;
        for (int i = 0; i < ledCount; ++i) {
            result.append(makeSample((i + 0.5) / ledCount, 0.5, hw, 0.5));
        }
        return result;
    }
    case Kind::Ring: {
        // Choose radius and half-footprint so neighboring footprints meet at chord distance
        // and stay inside the [0, 1] x [0, 1] placement box.
        const double stepHalf = std::sin(M_PI / ledCount);
        const double radius = 0.5 / (1.0 + stepHalf);
        const double half = radius * stepHalf;
        const double dir = shape.reverse ? -1.0 : 1.0;
        // Rotation only moves LED 0 around the ring. Rotating the box itself in normalized
        // coordinates would squash a round ring, because the canvas is not square.
        const double start = angle - M_PI / 2.0;
        const QPointF u(placement.width * half, 0);
        const QPointF v(0, placement.height * half);
        for (int i = 0; i < ledCount; ++i) {
            const double theta = start + dir * (2.0 * M_PI * i / ledCount);
            result.append({{qBound(0.0, cx + placement.width * radius * std::cos(theta), 1.0),
                            qBound(0.0, cy + placement.height * radius * std::sin(theta), 1.0)},
                           u, v});
        }
        return result;
    }
    case Kind::Frame: {
        // Measure the rotated box axes in canvas pixels so LEDs are spaced evenly along the
        // actual outline on the non-square canvas and footprints match neighbor spacing.
        const double lenX = std::hypot(cosA * placement.width * canvasW,
                                       sinA * placement.width * canvasH);
        const double lenY = std::hypot(-sinA * placement.height * canvasW,
                                       cosA * placement.height * canvasH);
        const double widthPx = lenX > 1e-9 ? lenX : 1.0;
        const double heightPx = lenY > 1e-9 ? lenY : 1.0;
        // A square footprint touching the box spans one interval on the inset
        // perimeter. Leave at least one pixel between opposite edges (half the
        // short side for sub-two-pixel boxes), even at the rounding boundary.
        const double side = 2.0 * (widthPx + heightPx) / (ledCount + 4);
        const double shortSide = qMin(widthPx, heightPx);
        const double minGap = qMin(1.0, shortSide / 2);
        const double inset = qMin(side, shortSide - minGap) / 2;
        const double iw = widthPx - 2 * inset;
        const double ih = heightPx - 2 * inset;
        const double perimeter = 2.0 * (iw + ih);
        const double halfSpacing = perimeter / (2.0 * ledCount);
        const double hw = halfSpacing / widthPx;
        const double hh = halfSpacing / heightPx;
        const double x0 = inset / widthPx;
        const double x1 = 1.0 - x0;
        const double y0 = inset / heightPx;
        const double y1 = 1.0 - y0;
        for (int i = 0; i < ledCount; ++i) {
            const double dist = shape.reverse
                ? (i == 0 ? 0.0 : perimeter - perimeter * i / ledCount)
                : (perimeter * i / ledCount);
            double lx = x0;
            double ly = y0;
            if (dist < iw) {
                const double t = iw > 0 ? qBound(0.0, dist / iw, 1.0) : 0.0;
                lx = x0 + t * (x1 - x0);
                ly = y0;
            } else if (dist < iw + ih) {
                const double t = ih > 0 ? qBound(0.0, (dist - iw) / ih, 1.0) : 0.0;
                lx = x1;
                ly = y0 + t * (y1 - y0);
            } else if (dist < 2.0 * iw + ih) {
                const double t = iw > 0 ? qBound(0.0, (dist - iw - ih) / iw, 1.0) : 0.0;
                lx = x1 - t * (x1 - x0);
                ly = y1;
            } else {
                const double t = ih > 0 ? qBound(0.0, (dist - 2.0 * iw - ih) / ih, 1.0) : 0.0;
                lx = x0;
                ly = y1 - t * (y1 - y0);
            }
            result.append(makeSample(lx, ly, hw, hh));
        }
        return result;
    }
    case Kind::Matrix: {
        const int cols = qBound(1, shape.columns, ledCount);
        const int rows = (ledCount + cols - 1) / cols;
        const double hw = 0.5 / cols;
        const double hh = 0.5 / rows;
        for (int i = 0; i < ledCount; ++i) {
            const int slot = shape.reverse ? (ledCount - 1 - i) : i;
            const int row = slot / cols;
            int col = slot % cols;
            if (shape.zigzag && (row % 2 == 1)) {
                col = cols - 1 - col;
            }
            result.append(makeSample((col + 0.5) / cols, (row + 0.5) / rows, hw, hh));
        }
        return result;
    }
    }
    return result;
}

Placement Shape::roundPlacement(Placement placement, bool zone, QSizeF canvasSize)
{
    const double canvasW = canvasSize.width() > 0 ? canvasSize.width() : CanvasWidth;
    const double canvasH = canvasSize.height() > 0 ? canvasSize.height() : CanvasHeight;
    const double minSize = zone ? 1e-7 : 0.02;
    constexpr double maxSize = 4.0;
    const double minDiameter = minSize * qMax(canvasW, canvasH);
    const double maxDiameter = maxSize * qMin(canvasW, canvasH);
    const double diameter = qBound(minDiameter,
                                   std::sqrt(placement.width * canvasW * placement.height * canvasH),
                                   maxDiameter);
    const double cx = placement.x + placement.width / 2.0;
    const double cy = placement.y + placement.height / 2.0;
    placement.width = diameter / canvasW;
    placement.height = diameter / canvasH;
    placement.x = cx - placement.width / 2.0;
    placement.y = cy - placement.height / 2.0;
    return Layout::constrained(placement, false, zone);
}
