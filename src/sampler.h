#pragma once
#include "layout.h"
#include "shape.h"
#include <QImage>

namespace Sampler {
QPointF point(const QJsonObject &device, const QJsonObject &led, const Placement &placement);
QList<QRgb> sample(const QImage &image, const QJsonObject &device, const Placement &placement,
                   const Shape &shape = {});
QList<QRgb> sampleZones(const QImage &image, const QJsonObject &device,
                        const QMap<QString, Placement> &zonePlacements,
                        const Placement &wholePlacement,
                        const QMap<QString, Shape> &zoneShapes = {});
}
