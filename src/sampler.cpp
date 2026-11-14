#include "sampler.h"
#include <QtMath>
#include <cmath>
#include <vector>

QPointF Sampler::point(const QJsonObject &device, const QJsonObject &led, const Placement &p)
{
    return Layout::ledPoint(device, led, p);
}

QList<QRgb> Sampler::sample(const QImage &image, const QJsonObject &device, const Placement &placement)
{
    struct Sum { quint64 r = 0, g = 0, b = 0; };
    // Row prefix sums keep large and overlapping footprints cheap, including rotated ones.
    const int stride = image.width() + 1;
    std::vector<Sum> rows(size_t(stride) * image.height());
    const auto rgb = image.convertToFormat(QImage::Format_RGB32);
    for (int y = 0; y < image.height(); ++y) {
        const auto *pixels = reinterpret_cast<const QRgb *>(rgb.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const auto previous = rows[y * stride + x];
            rows[y * stride + x + 1] = {previous.r + qRed(pixels[x]),
                                      previous.g + qGreen(pixels[x]), previous.b + qBlue(pixels[x])};
        }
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
            if (end > start) {
                const auto a = rows[y * stride + start], b = rows[y * stride + end];
                sum.r += b.r - a.r;
                sum.g += b.g - a.g;
                sum.b += b.b - a.b;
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
