#include "sampler.h"
#include <QtMath>
#include <cmath>

QPointF Sampler::point(const QJsonObject &device, const QJsonObject &led, const Placement &p)
{
    const auto size = device.value("size").toArray();
    if (size.size() != 2 || size[0].toDouble() <= 0 || size[1].toDouble() <= 0) {
        return {p.x, p.y};
    }
    const double x = ((led.value("x").toDouble() + 0.5) / size[0].toDouble() - 0.5) * p.width;
    const double y = ((led.value("y").toDouble() + 0.5) / size[1].toDouble() - 0.5) * p.height;
    const double angle = qDegreesToRadians(p.rotation);
    return {qBound(0.0, p.x + p.width / 2 + x * std::cos(angle) - y * std::sin(angle), 1.0),
            qBound(0.0, p.y + p.height / 2 + x * std::sin(angle) + y * std::cos(angle), 1.0)};
}

QList<QRgb> Sampler::sample(const QImage &image, const QJsonObject &device, const Placement &placement)
{
    QList<QRgb> colors;
    for (const auto &led : device.value("leds").toArray()) {
        const auto p = point(device, led.toObject(), placement);
        // This single-point kernel can be replaced with area averaging later.
        colors.append(image.isNull() ? qRgb(0, 0, 0)
                      : image.pixel(qBound(0, int(p.x() * image.width()), image.width() - 1),
                                    qBound(0, int(p.y() * image.height()), image.height() - 1)));
    }
    return colors;
}
