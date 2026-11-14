#pragma once
#include "sampler.h"
#include <QtMath>
#include <cmath>

// Brute-force inverse mapping independently checks the scanline implementation.
inline QRgb referenceSample(const QImage &image, const QJsonObject &device,
                            const QJsonObject &led, const Placement &p)
{
    const auto center = Sampler::point(device, led, p);
    const auto size = device.value("size").toArray();
    const double hw = p.width / size[0].toDouble() / 2;
    const double hh = p.height / size[1].toDouble() / 2;
    const double c = std::cos(qDegreesToRadians(p.rotation));
    const double s = std::sin(qDegreesToRadians(p.rotation));
    quint64 r = 0, g = 0, b = 0, n = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const double dx = (x + 0.5) / image.width() - center.x();
            const double dy = (y + 0.5) / image.height() - center.y();
            const double u = dx * c + dy * s, v = -dx * s + dy * c;
            if (u >= -hw - 1e-12 && u < hw - 1e-12 && v >= -hh - 1e-12 && v < hh - 1e-12) {
                const auto pixel = image.pixel(x, y);
                r += qRed(pixel); g += qGreen(pixel); b += qBlue(pixel); ++n;
            }
        }
    }
    return n ? qRgb(r / n, g / n, b / n)
        : image.pixel(qBound(0, int(center.x() * image.width()), image.width() - 1),
                      qBound(0, int(center.y() * image.height()), image.height() - 1));
}
