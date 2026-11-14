#include "outputcorrection.h"
#include <cmath>

QJsonObject OutputCorrection::defaults()
{
    return {{"gamma", 2.2}, {"saturation", 1.0}, {"brightness", 1.0}};
}

bool OutputCorrection::valid(const QString &key, const QJsonValue &value)
{
    if (!value.isDouble() || !std::isfinite(value.toDouble())) {
        return false;
    }
    const double number = value.toDouble();
    if (key == "gamma") {
        return number >= 1 && number <= 3;
    }
    if (key == "saturation") {
        return number >= 0 && number <= 2;
    }
    return key == "brightness" && number >= 0 && number <= 1;
}

OutputCorrection::OutputCorrection()
{
    configure(defaults());
}

void OutputCorrection::configure(const QJsonObject &values)
{
    const double gamma = values.value("gamma").toDouble(2.2);
    const double brightness = values.value("brightness").toDouble(1);
    m_saturation = values.value("saturation").toDouble(1);
    if (gamma != m_gamma) {
        m_gamma = gamma;
        for (int i = 0; i < 256; ++i) {
            m_gammaTable[i] = qRound(255 * std::pow(i / 255.0, gamma));
        }
    }
    if (brightness != m_brightness) {
        m_brightness = brightness;
        for (int i = 0; i < 256; ++i) {
            m_brightnessTable[i] = qRound(i * brightness);
        }
    }
}

QRgb OutputCorrection::apply(QRgb color) const
{
    int channels[] = {qRed(color), qGreen(color), qBlue(color)};
    if (m_saturation != 1) {
        const double luma = .2126 * channels[0] + .7152 * channels[1] + .0722 * channels[2];
        for (int &channel : channels) {
            channel = qBound(0, qRound(luma + m_saturation * (channel - luma)), 255);
        }
    }
    for (int &channel : channels) {
        channel = m_brightnessTable[m_gammaTable[channel]];
    }
    return qRgb(channels[0], channels[1], channels[2]);
}

void OutputCorrection::apply(QList<QRgb> &colors) const
{
    for (auto &color : colors) {
        color = apply(color);
    }
}
