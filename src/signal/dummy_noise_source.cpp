#include "signal/dummy_noise_source.h"
#include <complex>
#include <cmath>

namespace ccv2 {
bool DummyNoiseSource::configure(int channels, double fs, double low, double high, double rmsUv) {
    if (channels < 1 || channels > 1024 || !std::isfinite(fs) || fs < 1 ||
        !std::isfinite(low) || !std::isfinite(high) || low <= 0 || high <= low || high >= fs * 0.49 ||
        !std::isfinite(rmsUv) || rmsUv <= 0 || rmsUv > 100) return false;
    BiquadCascade prototype = BiquadCascade::butterworthHighpass(low, fs, 4);
    prototype.sections += BiquadCascade::butterworthLowpass(high, fs, 4).sections;
    // A unit-variance discrete white sequence has one-sided PSD 2/Fs.
    // Normalize the actual digital transfer function, including both rolloffs.
    constexpr int intervals = 8192;
    constexpr double pi = 3.14159265358979323846;
    double integral = 0;
    for (int i = 0; i <= intervals; ++i) {
        const double f = low + (high - low) * i / intervals;
        const auto z = std::exp(std::complex<double>(0, -2 * pi * f / fs));
        std::complex<double> h(1, 0);
        for (const auto &s : prototype.sections)
            h *= (s.b0 + s.b1 * z + s.b2 * z * z) / (1.0 + s.a1 * z + s.a2 * z * z);
        integral += std::norm(h) * ((i == 0 || i == intervals) ? 0.5 : 1.0);
    }
    m_bandFraction = 2.0 / fs * integral * (high - low) / intervals;
    if (!std::isfinite(m_bandFraction) || m_bandFraction <= 0) return false;
    m_scale = rmsUv / std::sqrt(m_bandFraction);
    m_filters.fill(prototype, channels);
    reset();
    return true;
}

void DummyNoiseSource::reset(quint32 seed) {
    m_rng.seed(seed); m_normal.reset();
    for (auto &filter : m_filters) filter.reset();
    // Begin in the stationary regime, while leaving the stream timestamp at zero.
    for (int i = 0; i < 512; ++i)
        for (auto &filter : m_filters) filter.process(m_normal(m_rng));
}

double DummyNoiseSource::nextInputUv(int channel) {
    if (channel < 0 || channel >= m_filters.size()) return 0;
    return m_filters[channel].process(m_normal(m_rng)) * m_scale;
}
} // namespace ccv2
