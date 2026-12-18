#pragma once
#include "signal/spike_filter.h"
#include <random>

namespace ccv2 {
// Continuous independent Gaussian channels, fourth-order HP + fourth-order LP.
// Target RMS is defined by the one-sided PSD integral between lowHz and highHz,
// before the downstream ADC quantizer. No per-block rescaling or replay table.
class DummyNoiseSource {
public:
    bool configure(int channels, double sampleRate, double lowHz, double highHz, double rmsUv);
    void reset(quint32 seed = 0x4e4f4953u);
    double nextInputUv(int channel);
    double bandVarianceFraction() const { return m_bandFraction; }
private:
    QVector<BiquadCascade> m_filters;
    double m_scale = 0, m_bandFraction = 0;
    std::mt19937 m_rng{0x4e4f4953u};
    std::normal_distribution<double> m_normal{0, 1};
};
} // namespace ccv2
