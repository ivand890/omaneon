#include "sampler.h"
#include <QtMath>
#include <array>
#include <cmath>
#include <deque>

namespace {
struct PreparedFootprint
{
    std::array<QPointF, 4> corners;
    int top = 0;
    int bottom = 0;
    int fallbackX = 0;
    int fallbackY = 0;
};

struct ShapeCacheKey
{
    Shape shape;
    int ledCount = 0;
    Placement placement;
    int width = 0;
    int height = 0;
    bool operator==(const ShapeCacheKey &other) const
    {
        return shape == other.shape && ledCount == other.ledCount
            && placement == other.placement
            && width == other.width && height == other.height;
    }
};

struct ShapeCacheEntry
{
    ShapeCacheKey key;
    QList<PreparedFootprint> footprints;
};

constexpr std::size_t MaxShapeCacheEntries = 128;

PreparedFootprint prepareFootprint(const QPointF &center, const QPointF &u, const QPointF &v,
                                   int width, int height)
{
    PreparedFootprint prepared;
    const QPointF raw[4]{center - u - v, center + u - v, center + u + v, center - u + v};
    double minY = raw[0].y() * height;
    double maxY = minY;
    for (int i = 0; i < 4; ++i) {
        const double px = raw[i].x() * width;
        const double py = raw[i].y() * height;
        prepared.corners[i] = {px, py};
        minY = qMin(minY, py);
        maxY = qMax(maxY, py);
    }
    prepared.top = qBound(0, int(std::ceil(minY - 0.5)), height);
    // Match QPolygonF::boundingRect().bottom() from the original grid sampler.
    // Using maxY directly can round to the other side of a pixel center.
    const double bottom = minY + (maxY - minY);
    prepared.bottom = qBound(0, int(std::ceil(bottom - 0.5)), height);
    prepared.fallbackX = qBound(0, int(center.x() * width), width - 1);
    prepared.fallbackY = qBound(0, int(center.y() * height), height - 1);
    return prepared;
}

QRgb averageFootprint(const QImage &rgb, const PreparedFootprint &footprint, const QImage &fallback)
{
    quint64 sumR = 0, sumG = 0, sumB = 0;
    quint64 count = 0;
    const int width = rgb.width();
    // Pixel centres inside a half-open rectangle avoid counting shared grid edges twice.
    for (int y = footprint.top; y < footprint.bottom; ++y) {
        double left = width;
        double right = 0;
        for (int edge = 0; edge < 4; ++edge) {
            const auto &a = footprint.corners[edge];
            const auto &b = footprint.corners[(edge + 1) % 4];
            if ((a.y() <= y + 0.5 && b.y() > y + 0.5)
                || (b.y() <= y + 0.5 && a.y() > y + 0.5)) {
                const double x = a.x() + (y + 0.5 - a.y()) * (b.x() - a.x()) / (b.y() - a.y());
                left = qMin(left, x);
                right = qMax(right, x);
            }
        }
        const int start = qBound(0, int(std::ceil(left - 0.5 - 1e-9)), width);
        const int end = qBound(0, int(std::ceil(right - 0.5 - 1e-9)), width);
        const auto *pixels = reinterpret_cast<const QRgb *>(rgb.constScanLine(y));
        for (int x = start; x < end; ++x) {
            sumR += qRed(pixels[x]);
            sumG += qGreen(pixels[x]);
            sumB += qBlue(pixels[x]);
        }
        if (end > start) {
            count += quint64(end - start);
        }
    }
    // Tiny or clipped footprints still represent at least one canvas pixel.
    if (count) {
        return qRgb(int(sumR / count), int(sumG / count), int(sumB / count));
    }
    // Grid sampling historically returned the source pixel before format conversion.
    return fallback.pixel(footprint.fallbackX, footprint.fallbackY);
}

const QList<PreparedFootprint> &cachedShapeFootprints(const Shape &shape, int ledCount,
                                                      const Placement &placement,
                                                      int width, int height)
{
    // Avoid recomputing shape trigonometry every frame when layout and LED count are steady.
    thread_local std::deque<ShapeCacheEntry> cache;
    const ShapeCacheKey key{shape, ledCount, placement, width, height};
    for (auto it = cache.begin(); it != cache.end(); ++it) {
        if (it->key == key) {
            if (it != cache.begin()) {
                auto entry = std::move(*it);
                cache.erase(it);
                cache.push_front(std::move(entry));
            }
            return cache.front().footprints;
        }
    }
    const auto geometry = Shape::samples(shape, ledCount, placement, QSizeF(width, height));
    QList<PreparedFootprint> footprints;
    footprints.reserve(geometry.size());
    for (const auto &s : geometry) {
        footprints.append(prepareFootprint(s.center, s.u, s.v, width, height));
    }
    if (cache.size() >= MaxShapeCacheEntries) {
        cache.pop_back();
    }
    cache.push_front({key, std::move(footprints)});
    return cache.front().footprints;
}

QList<QRgb> sampleShape(const QImage &rgb, const Shape &shape, int ledCount,
                        const Placement &placement)
{
    if (ledCount <= 0) {
        return {};
    }
    if (rgb.isNull()) {
        return QList<QRgb>(ledCount, qRgb(0, 0, 0));
    }
    const auto &footprints = cachedShapeFootprints(shape, ledCount, placement,
                                                   rgb.width(), rgb.height());
    QList<QRgb> colors;
    colors.reserve(footprints.size());
    for (const auto &footprint : footprints) {
        colors.append(averageFootprint(rgb, footprint, rgb));
    }
    return colors;
}
}

QPointF Sampler::point(const QJsonObject &device, const QJsonObject &led, const Placement &p)
{
    return Layout::ledPoint(device, led, p);
}

QList<QRgb> Sampler::sample(const QImage &image, const QJsonObject &device,
                            const Placement &placement, const Shape &shape)
{
    // Footprints are read straight from the canvas: they tile a placement, so a frame costs
    // at most the placed area, with no per-frame table over the whole canvas.
    const auto rgb = image.format() == QImage::Format_RGB32 || image.format() == QImage::Format_ARGB32
        ? image : image.convertToFormat(QImage::Format_RGB32);
    const auto leds = device.value("leds").toArray();
    if (!shape.isDefault()) {
        return sampleShape(rgb, shape, int(leds.size()), placement);
    }
    const auto size = device.value("size").toArray();
    const double width = size.size() == 2 ? qMax(1.0, size[0].toDouble()) : 1;
    const double height = size.size() == 2 ? qMax(1.0, size[1].toDouble()) : 1;
    const double angle = qDegreesToRadians(placement.rotation);
    const QPointF u(std::cos(angle) * placement.width / width / 2,
                    std::sin(angle) * placement.width / width / 2);
    const QPointF v(-std::sin(angle) * placement.height / height / 2,
                    std::cos(angle) * placement.height / height / 2);
    QList<QRgb> colors;
    colors.reserve(leds.size());
    for (const auto &led : leds) {
        if (image.isNull()) {
            colors.append(qRgb(0, 0, 0));
            continue;
        }
        const auto center = point(device, led.toObject(), placement);
        colors.append(averageFootprint(rgb, prepareFootprint(center, u, v,
                                                             rgb.width(), rgb.height()), image));
    }
    return colors;
}

QList<QRgb> Sampler::sampleZones(const QImage &image, const QJsonObject &device,
                                 const QMap<QString, Placement> &zonePlacements,
                                 const Placement &wholePlacement,
                                 const QMap<QString, Shape> &zoneShapes)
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
        const auto zoneId = zone.value("id").toString();
        const auto seeded = Layout::zonePlacementFromWhole(device, zone, wholePlacement);
        const Placement placement = zonePlacements.value(zoneId, seeded);
        const Shape shape = zoneShapes.value(zoneId);
        if (!shape.isDefault()) {
            // A shaped zone uses its shape even when its placement was never changed.
            const auto sampled = sampleShape(rgb, shape, int(zoneLeds.size()), placement);
            const qsizetype count = qMin(zoneLeds.size(), sampled.size());
            for (qsizetype i = 0; i < count; ++i) {
                const int index = zoneLeds[i].toInt(-1);
                if (index >= 0 && index < colors.size()) {
                    colors[index] = sampled[i];
                }
            }
            continue;
        }
        if (placement == seeded) {
            // Sample zones that never moved with the whole device's own geometry: recomputing
            // it from the zone rounds differently and can gain or lose a pixel at an edge.
            for (const auto &index : zoneLeds) {
                unmovedIndexes.append(index.toInt());
                unmovedLeds.append(leds.at(index.toInt()));
            }
            continue;
        }
        const auto zonePositions = zone.value("positions").toArray();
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
    if (!unmovedLeds.isEmpty()) {
        const QJsonObject unmoved{{"size", device.value("size")}, {"leds", unmovedLeds}};
        const auto sampled = sample(rgb, unmoved, wholePlacement);
        for (qsizetype i = 0; i < sampled.size(); ++i) {
            colors[unmovedIndexes[i]] = sampled[i];
        }
    }
    return colors;
}
