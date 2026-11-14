#pragma once

#include <QImage>
#include <QJsonObject>
#include <array>

// Display-space chroma adjustment, followed by LED transfer intensity and white balance.
class OutputCorrection
{
public:
    OutputCorrection();
    void configure(const QJsonObject &values);
    QRgb apply(QRgb color) const;
    void apply(QList<QRgb> &colors) const;
    static QJsonObject defaults();
    static bool valid(const QString &key, const QJsonValue &value);
private:
    double m_gamma = -1;
    double m_saturation = 1;
    double m_brightness = -1;
    std::array<int, 256> m_gammaTable;
    std::array<double, 3> m_gains{{-1, -1, -1}};
    std::array<std::array<int, 256>, 3> m_outputTables;
};
