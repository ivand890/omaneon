// Source: original work for Omaneon; no external FFT or analysis sources.
#include "audioanalyzer.h"
#include <algorithm>
#include <cmath>
#include <complex>

namespace {
constexpr double Pi = 3.14159265358979323846;

double normalized(double amplitude)
{
    return amplitude <= 0.001 ? 0 : std::clamp((20 * std::log10(amplitude) + 60) / 60, 0.0, 1.0);
}

void smooth(double &value, double target, double seconds)
{
    const double tau = target > value ? 0.030 : 0.250;
    value += (target - value) * (1 - std::exp(-seconds / tau));
    // End the release tail at a sub-visible value, including exact digital silence.
    if (value < 0.0001) {
        value = 0;
    }
}
}

void AudioAnalyzer::reset()
{
    m_sampleRate = 0;
    m_size = 0;
    m_values = {};
}

void AudioAnalyzer::add(const float *mono, std::size_t count, int sampleRate)
{
    if (!mono || sampleRate <= 0) {
        reset();
        return;
    }
    if (sampleRate != m_sampleRate) {
        reset();
        m_sampleRate = sampleRate;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const double sample = mono[i];
        m_pcm[m_size++] = std::isfinite(sample) ? std::clamp(sample, -1.0, 1.0) : 0;
        if (m_size == FftSize) {
            analyze();
            m_size = 0;
        }
    }
}

void AudioAnalyzer::analyze()
{
    std::array<std::complex<double>, FftSize> bins;
    double energy = 0;
    double windowSum = 0;
    for (int i = 0; i < FftSize; ++i) {
        const double window = 0.5 - 0.5 * std::cos(2 * Pi * i / (FftSize - 1));
        bins[i] = m_pcm[i] * window;
        windowSum += window;
        energy += m_pcm[i] * m_pcm[i];
    }
    // Bit reversal puts each radix-2 butterfly's inputs next to one another.
    for (unsigned i = 1, j = 0; i < FftSize; ++i) {
        unsigned bit = FftSize / 2;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(bins[i], bins[j]);
        }
    }
    for (int size = 2; size <= FftSize; size *= 2) {
        const auto step = std::polar(1.0, -2 * Pi / size);
        for (int start = 0; start < FftSize; start += size) {
            std::complex<double> phase = 1;
            for (int j = 0; j < size / 2; ++j) {
                const auto even = bins[start + j];
                const auto odd = phase * bins[start + j + size / 2];
                bins[start + j] = even + odd;
                bins[start + j + size / 2] = even - odd;
                phase *= step;
            }
        }
    }
    AudioValues target;
    target.level = normalized(std::sqrt(energy / FftSize));
    std::array<bool, 32> occupied{};
    for (int i = 1; i <= FftSize / 2; ++i) {
        const double hz = double(i) * m_sampleRate / FftSize;
        const double amplitude = std::abs(bins[i]) * (i == FftSize / 2 ? 1 : 2) / windowSum;
        if (hz >= 20 && hz < 250) {
            target.bass = std::max(target.bass, amplitude);
        } else if (hz >= 250 && hz < 4000) {
            target.mid = std::max(target.mid, amplitude);
        } else if (hz >= 4000 && hz <= 16000) {
            target.treble = std::max(target.treble, amplitude);
        }
        if (hz >= 30 && hz < 16000) {
            const int band = int(32 * std::log(hz / 30) / std::log(16000.0 / 30));
            occupied[band] = true;
            target.spectrum[band] = std::max(target.spectrum[band], amplitude);
        }
    }
    for (std::size_t band = 0; band < target.spectrum.size(); ++band) {
        if (occupied[band]) {
            continue;
        }
        // Narrow low bands still respond even when no FFT bin center falls inside.
        const double center = 30 * std::pow(16000.0 / 30, (band + 0.5) / 32);
        const double position = center * FftSize / m_sampleRate;
        if (position <= FftSize / 2) {
            const int lower = int(position);
            const int upper = std::min(lower + 1, FftSize / 2);
            const auto amplitude = [&](int bin) {
                return std::abs(bins[bin]) * (bin == 0 || bin == FftSize / 2 ? 1 : 2) / windowSum;
            };
            target.spectrum[band] = amplitude(lower) * (1 - (position - lower))
                + amplitude(upper) * (position - lower);
        }
    }
    const double seconds = double(FftSize) / m_sampleRate;
    smooth(m_values.level, target.level, seconds);
    smooth(m_values.bass, normalized(target.bass), seconds);
    smooth(m_values.mid, normalized(target.mid), seconds);
    smooth(m_values.treble, normalized(target.treble), seconds);
    for (std::size_t i = 0; i < target.spectrum.size(); ++i) {
        smooth(m_values.spectrum[i], normalized(target.spectrum[i]), seconds);
    }
}
