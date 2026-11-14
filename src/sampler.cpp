#include "sampler.h"
#include <QtMath>
#include <cmath>

QPointF Sampler::point(const QJsonObject &device, const QJsonObject &led, const Placement &p)
{
    return Layout::ledPoint(device, led, p);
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
