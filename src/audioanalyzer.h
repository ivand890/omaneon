// Source: original work for Omaneon; no external FFT or analysis sources.
#pragma once

#include <array>
#include <cstddef>

struct AudioValues
{
    double level = 0;
    double bass = 0;
    double mid = 0;
    double treble = 0;
    std::array<double, 32> spectrum{};
};

// Pure streaming analysis: call from one thread, with mono PCM in sample order.
class AudioAnalyzer
{
public:
    static constexpr int FftSize = 2048;
    void reset();
    void add(const float *mono, std::size_t count, int sampleRate);
    const AudioValues &values() const { return m_values; }
private:
    void analyze();
    int m_sampleRate = 0;
    int m_size = 0;
    std::array<double, FftSize> m_pcm{};
    AudioValues m_values;
};
