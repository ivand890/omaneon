// Source: original work for Omaneon; saturation and time-based screen blending.
#include "screenview.h"
#include <QPainter>
#include <cmath>

namespace {
QImage withSaturation(const QImage &frame, double saturation)
{
    if (saturation == 1) {
        return frame;
    }
    auto image = frame.convertToFormat(QImage::Format_RGB32);
    for (int y = 0; y < image.height(); ++y) {
        auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const QRgb pixel = line[x];
            const int gray = qGray(pixel);
            const auto channel = [gray, saturation](int value) {
                return qBound(0, qRound(gray + saturation * (value - gray)), 255);
            };
            line[x] = qRgb(channel(qRed(pixel)), channel(qGreen(pixel)), channel(qBlue(pixel)));
        }
    }
    return image;
}
}

ScreenView::ScreenView(QQuickItem *parent) : QQuickPaintedItem(parent)
{
    setOpaquePainting(true);
    connect(this, &ScreenView::timeChanged, this, [this] {
        if (!m_frame.isNull()) {
            polish();
        }
    });
    connect(this, &ScreenView::smoothingChanged, this, &ScreenView::polish);
    connect(this, &ScreenView::saturationChanged, this, [this] {
        m_targetDirty = true;
        polish();
    });
}

void ScreenView::setFrame(const QVariant &value)
{
    const auto frame = value.value<QImage>();
    if (m_frame.cacheKey() == frame.cacheKey()) {
        return;
    }
    m_frame = frame;
    m_targetDirty = true;
    if (frame.isNull()) {
        m_target = m_base = m_output = {};
        update();
    }
    polish();
    emit frameChanged();
}

void ScreenView::updatePolish()
{
    if (m_frame.isNull()) {
        return;
    }
    if (!m_targetDirty && m_base.isNull()) {
        m_lastTime = m_time;
        return;
    }
    if (m_targetDirty) {
        const auto target = withSaturation(m_frame, qBound(0.0, m_saturation, 2.0));
        if (target != m_target) {
            m_target = target;
            m_base = m_output;
            m_transitionTime = m_lastTime;
        }
        m_targetDirty = false;
    }
    if (m_smoothing <= 0 || m_base.isNull() || m_base.size() != m_target.size()
        || m_time < m_lastTime) {
        m_output = m_target;
        m_base = {};
    } else {
        // Hold the transition's starting image until a new frame arrives.
        // Feeding back rounded RGB would leave persistent residual colors.
        const double weight = -std::expm1(-(m_time - m_transitionTime) / m_smoothing);
        if (weight >= 255.0 / 256.0) {
            m_output = m_target;
            m_base = {};
        } else {
            m_output = m_base.copy();
            QPainter painter(&m_output);
            painter.setOpacity(weight);
            painter.drawImage(0, 0, m_target);
        }
    }
    m_lastTime = m_time;
    update();
}

void ScreenView::paint(QPainter *painter)
{
    if (m_output.isNull()) {
        painter->fillRect(boundingRect(), Qt::black);
    } else {
        painter->drawImage(boundingRect(), m_output);
    }
}
