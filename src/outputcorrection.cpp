#include "outputcorrection.h"
#include <cmath>

QJsonObject OutputCorrection::defaults()
{
    return {{"gamma", 2.2}, {"saturation", 1.0}, {"brightness", 1.0},
            {"red", 1.0}, {"green", 1.0}, {"blue", 1.0}};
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
    return (key == "brightness" || key == "red" || key == "green" || key == "blue")
        && number >= 0 && number <= 1;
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
    const std::array<double, 3> gains{{values.value("red").toDouble(1),
                                     values.value("green").toDouble(1),
                                     values.value("blue").toDouble(1)}};
    for (int channel = 0; channel < 3; ++channel) {
        if (brightness != m_brightness || gains[channel] != m_gains[channel]) {
            for (int i = 0; i < 256; ++i) {
                m_outputTables[channel][i] = qRound(qRound(i * brightness) * gains[channel]);
            }
        }
    }
    m_brightness = brightness;
    m_gains = gains;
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
    for (int i = 0; i < 3; ++i) {
        channels[i] = m_outputTables[i][m_gammaTable[channels[i]]];
    }
    return qRgb(channels[0], channels[1], channels[2]);
}

void OutputCorrection::apply(QList<QRgb> &colors) const
{
    for (auto &color : colors) {
        color = apply(color);
    }
}
