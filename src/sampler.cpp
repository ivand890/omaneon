#include "sampler.h"
#include <QtMath>
#include <cmath>

QPointF Sampler::point(const QJsonObject &device, const QJsonObject &led, const Placement &p)
{
    return Layout::ledPoint(device, led, p);
}

QList<QRgb> Sampler::sample(const QImage &image, const QJsonObject &device, const Placement &placement)
{
    struct Sum { quint64 r = 0, g = 0, b = 0; };
    // Footprints are read straight from the canvas: they tile a placement, so a frame costs
    // at most the placed area, with no per-frame table over the whole canvas.
    const auto rgb = image.format() == QImage::Format_RGB32 || image.format() == QImage::Format_ARGB32
        ? image : image.convertToFormat(QImage::Format_RGB32);
    const auto size = device.value("size").toArray();
    const double width = size.size() == 2 ? qMax(1.0, size[0].toDouble()) : 1;
    const double height = size.size() == 2 ? qMax(1.0, size[1].toDouble()) : 1;
    const double angle = qDegreesToRadians(placement.rotation);
    const QPointF u(std::cos(angle) * placement.width / width / 2,
                    std::sin(angle) * placement.width / width / 2);
    const QPointF v(-std::sin(angle) * placement.height / height / 2,
                    std::cos(angle) * placement.height / height / 2);
    QList<QRgb> colors;
    for (const auto &led : device.value("leds").toArray()) {
        if (image.isNull()) {
            colors.append(qRgb(0, 0, 0));
            continue;
        }
        const auto center = point(device, led.toObject(), placement);
        QPolygonF corners;
        for (auto corner : {center - u - v, center + u - v, center + u + v, center - u + v}) {
            corners.append({corner.x() * image.width(), corner.y() * image.height()});
        }
        const auto bounds = corners.boundingRect();
        const int top = qBound(0, int(std::ceil(bounds.top() - 0.5)), image.height());
        const int bottom = qBound(0, int(std::ceil(bounds.bottom() - 0.5)), image.height());
        Sum sum;
        quint64 count = 0;
        // Pixel centres inside a half-open rectangle avoid counting shared grid edges twice.
        for (int y = top; y < bottom; ++y) {
            double left = image.width(), right = 0;
            for (int edge = 0; edge < 4; ++edge) {
                const auto a = corners[edge], b = corners[(edge + 1) % 4];
                if ((a.y() <= y + 0.5 && b.y() > y + 0.5)
                    || (b.y() <= y + 0.5 && a.y() > y + 0.5)) {
                    const double x = a.x() + (y + 0.5 - a.y()) * (b.x() - a.x()) / (b.y() - a.y());
                    left = qMin(left, x);
                    right = qMax(right, x);
                }
            }
            const int start = qBound(0, int(std::ceil(left - 0.5 - 1e-9)), image.width());
            const int end = qBound(0, int(std::ceil(right - 0.5 - 1e-9)), image.width());
            const auto *pixels = reinterpret_cast<const QRgb *>(rgb.constScanLine(y));
            for (int x = start; x < end; ++x) {
                sum.r += qRed(pixels[x]);
                sum.g += qGreen(pixels[x]);
                sum.b += qBlue(pixels[x]);
            }
            if (end > start) {
                count += end - start;
            }
        }
        // Tiny or clipped footprints still represent at least one canvas pixel.
        colors.append(count ? qRgb(sum.r / count, sum.g / count, sum.b / count)
                      : image.pixel(qBound(0, int(center.x() * image.width()), image.width() - 1),
                                    qBound(0, int(center.y() * image.height()), image.height() - 1)));
    }
    return colors;
}

QList<QRgb> Sampler::sampleZones(const QImage &image, const QJsonObject &device,
                                 const QMap<QString, Placement> &zonePlacements,
                                 const Placement &wholePlacement)
{
    const auto leds = device.value("leds").toArray();
    const auto zones = device.value("zones").toArray();
    if (zones.isEmpty()) {
        return sample(image, device, wholePlacement);
    }
    QList<QRgb> colors(leds.size(), qRgb(0, 0, 0));
    if (image.isNull() || leds.isEmpty()) {
        return colors;
    }
    const auto rgb = image.format() == QImage::Format_RGB32 || image.format() == QImage::Format_ARGB32
        ? image : image.convertToFormat(QImage::Format_RGB32);
    QJsonArray unmovedLeds;
    QList<int> unmovedIndexes;
    for (const auto &value : zones) {
        const auto zone = value.toObject();
        const auto zoneLeds = zone.value("leds").toArray();
        if (zoneLeds.isEmpty()) {
            continue;
        }
        const auto zonePositions = zone.value("positions").toArray();
        const auto zoneId = zone.value("id").toString();
        const auto seeded = Layout::zonePlacementFromWhole(device, zone, wholePlacement);
        const Placement placement = zonePlacements.value(zoneId, seeded);
        if (placement == seeded) {
            // Sample zones that never moved with the whole device's own geometry: recomputing
            // it from the zone rounds differently and can gain or lose a pixel at an edge.
            for (const auto &index : zoneLeds) {
                unmovedIndexes.append(index.toInt());
                unmovedLeds.append(leds.at(index.toInt()));
            }
            continue;
        }
        QJsonArray virtualLeds;
        for (qsizetype i = 0; i < zonePositions.size(); ++i) {
            const auto pos = zonePositions[i].toArray();
            virtualLeds.append(QJsonObject{{"x", pos[0].toInt()}, {"y", pos[1].toInt()}});
        }
        const QJsonObject virtualDevice{{"size", zone.value("size")}, {"leds", virtualLeds}};
        const auto sampled = sample(rgb, virtualDevice, placement);
        const qsizetype count = qMin(zoneLeds.size(), sampled.size());
        for (qsizetype i = 0; i < count; ++i) {
            const int index = zoneLeds[i].toInt(-1);
            if (index >= 0 && index < colors.size()) {
                colors[index] = sampled[i];
            }
        }
    }
    const QJsonObject unmoved{{"size", device.value("size")}, {"leds", unmovedLeds}};
    const auto sampled = sample(rgb, unmoved, wholePlacement);
    for (qsizetype i = 0; i < sampled.size(); ++i) {
        colors[unmovedIndexes[i]] = sampled[i];
    }
    return colors;
}
