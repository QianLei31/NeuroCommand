#include "signal/spike_probe.h"
#include "core/constants.h"
#include "signal/spike_filter.h"
#include <QJsonArray>
#include <QtMath>
#include <algorithm>
#include <cmath>

namespace ccv2 {
namespace {
constexpr double lsb = kAdcVoltsPerCode;

QVector<double> filtered(const QVector<double> &volts, double fs, double highpass,
                         double lowpass, double thresholdV, QVector<int> *events, double refractoryMs,
                         int order, int notch) {
    SpikeProcConfig cfg;
    cfg.sampleRate = fs; cfg.band = SpikeProcConfig::SpikeBand;
    cfg.filterOrder = order; cfg.notchHz = notch;
    cfg.highpassHz = highpass; cfg.spikeLowpassHz = lowpass;
    cfg.absoluteThreshold = true; cfg.absThresholdV = thresholdV;
    cfg.negativePolarity = true; cfg.refractoryMs = refractoryMs;
    SpikeProcessor processor; processor.configure(1, cfg);
    QVector<double> output; QVector<bool> flags;
    processor.processChannel(0, volts, output, flags);
    if (events) for (int i = 0; i < flags.size(); ++i) if (flags[i]) events->append(i);
    return output;
}
QJsonArray doubles(const QVector<double> &values) {
    QJsonArray out; for (double v : values) out.append(v); return out;
}
QJsonArray indices(const QVector<int> &values) {
    QJsonArray out; for (int v : values) out.append(v); return out;
}
}

SpikeProbeResult evaluateSpikeProbe(const QVector<float> &adcVolts, const SpikeProbeConfig &cfg) {
    SpikeProbeResult r; r.config = cfg;
    auto fail = [&](const QString &why) { r.error = why; return r; };
    if (!std::isfinite(cfg.sampleRate) || cfg.sampleRate < 2000 || cfg.sampleRate > 200000 ||
        !std::isfinite(cfg.gain) || cfg.gain <= 0 || cfg.gain > 1e6 ||
        !std::isfinite(cfg.amplitudeUv) || cfg.amplitudeUv <= 0 || cfg.amplitudeUv > 10000 ||
        !std::isfinite(cfg.widthMs) || cfg.widthMs < 0.2 || cfg.widthMs > 5 ||
        !std::isfinite(cfg.rateHz) || cfg.rateHz < 1 || cfg.rateHz > 100 ||
        !std::isfinite(cfg.thresholdSigma) || cfg.thresholdSigma < 1 || cfg.thresholdSigma > 12 ||
        !std::isfinite(cfg.refractoryMs) || cfg.refractoryMs < 0.5 || cfg.refractoryMs > 10)
        return fail(QStringLiteral("Spike参数无效，或每通道采样率不足2 kHz"));
    if (adcVolts.size() > 65536 || adcVolts.size() < std::ceil(cfg.sampleRate * 0.12))
        return fail(QStringLiteral("可用连续片段不足120 ms，请重新采集"));
    const int n = adcVolts.size();
    if (!std::isfinite(cfg.highpassHz) || !std::isfinite(cfg.lowpassHz) ||
        cfg.highpassHz < 50 || cfg.highpassHz >= qMin(cfg.lowpassHz, cfg.sampleRate * 0.45) ||
        (cfg.filterOrder != 2 && cfg.filterOrder != 4 && cfg.filterOrder != 6 && cfg.filterOrder != 8) ||
        (cfg.notchHz != 0 && cfg.notchHz != 50 && cfg.notchHz != 60))
        return fail(QStringLiteral("滤波参数无效：高通至少50 Hz，且须低于实际低通截止频率"));
    const int length = qCeil(cfg.sampleRate * cfg.widthMs / 1000);
    if (length < 6) return fail(QStringLiteral("此采样率下波宽不足6个采样点"));
    if (length < 12) r.warnings << QStringLiteral("每个spike采样点较少，形状分辨率有限");
    const int interval = qRound(cfg.sampleRate / cfg.rateHz);
    if (interval < length + qCeil(cfg.sampleRate * 0.004))
        return fail(QStringLiteral("注入事件间距过短，请降低频率或波宽"));
    if (interval <= qCeil(cfg.sampleRate * cfg.refractoryMs / 1000))
        r.warnings << QStringLiteral("注入间隔不大于不应期，可能因设置导致漏检");
    const double settling = qMax(0.05, qMax(5.0*cfg.filterOrder/(2*3.141592653589793*cfg.highpassHz), cfg.notchHz ? 0.25 : 0.0));
    r.evaluationStart = qCeil(cfg.sampleRate * settling);
    if (r.evaluationStart + length + qCeil(cfg.sampleRate*0.012) >= n)
        return fail(QStringLiteral("片段不足以覆盖当前滤波器稳定时间，请提高截止频率或降低阶数"));
    r.highpassHz = cfg.highpassHz;
    r.lowpassHz = qMin(cfg.lowpassHz, cfg.sampleRate * 0.45);
    if (r.lowpassHz != cfg.lowpassHz) r.warnings << QStringLiteral("低通已按每路采样率限制到 %1 Hz").arg(r.lowpassHz);
    r.originalV.resize(n); r.mixedV.resize(n);
    QVector<double> input(n);
    double minimum = 1.8, maximum = 0;
    for (int i = 0; i < n; ++i) {
        const double value = adcVolts[i];
        if (!std::isfinite(value) || value < 0 || value > 1.8)
            return fail(QStringLiteral("背景片段包含无效ADC值"));
        r.originalV[i] = value; r.mixedV[i] = value;
        input[i] = value / cfg.gain;
        minimum = qMin(minimum, value); maximum = qMax(maximum, value);
    }
    if (minimum == maximum) r.warnings << QStringLiteral("背景为恒定码，不能作为真实噪声结论");
    auto baseline = filtered(input, cfg.sampleRate, r.highpassHz, r.lowpassHz, -1.0, nullptr, cfg.refractoryMs, cfg.filterOrder, cfg.notchHz);
    double sumSq = 0;
    for (int i = r.evaluationStart; i < n; ++i) sumSq += baseline[i] * baseline[i];
    r.backgroundRmsUv = std::sqrt(sumSq / (n - r.evaluationStart)) * 1e6;
    // Estimate the threshold from the unmodified background, then hold it fixed
    // for the control and injected traces. Spikes cannot inflate their own threshold.
    r.thresholdUv = -qMax(cfg.thresholdSigma * r.backgroundRmsUv, 0.5 * lsb / cfg.gain * 1e6);
    QVector<int> backgroundEvents;
    baseline = filtered(input, cfg.sampleRate, r.highpassHz, r.lowpassHz, r.thresholdUv * 1e-6, &backgroundEvents, cfg.refractoryMs, cfg.filterOrder, cfg.notchHz);
    for (int i : backgroundEvents) if (i >= r.evaluationStart) r.backgroundDetections << i;

    QVector<double> waveform(length), injected(n, 0);
    double negativePeak = 0;
    // Same biphasic family as the built-in spike dummy. Discrete normalization
    // makes the requested amplitude the negative input peak at the actual Fs.
    for (int i = 0; i < length; ++i) {
        const double t = double(i) / length;
        waveform[i] = -std::exp(-std::pow(t - 0.22, 2) / (2 * 0.06 * 0.06)) +
                       0.35 * std::exp(-std::pow(t - 0.52, 2) / (2 * 0.12 * 0.12));
        negativePeak = qMax(negativePeak, -waveform[i]);
    }
    for (auto &value : waveform) value *= cfg.amplitudeUv * 1e-6 / negativePeak;
    auto &starts = r.injectionStarts;
    if (cfg.enabled) {
        const int margin = qCeil(cfg.sampleRate * 0.006);
        for (int start = r.evaluationStart + margin; start + length + margin < n; start += interval) {
            starts << start;
            for (int i = 0; i < length; ++i) injected[start + i] += waveform[i];
        }
        int visibleSamples = 0;
        for (int i = 0; i < n; ++i) {
            const double combined = r.originalV[i] + injected[i] * cfg.gain;
            if (combined < 0 || combined > 4095 * lsb) ++r.clipped;
            const int code = qBound(0, qRound(combined / lsb), 4095);
            r.mixedV[i] = code * lsb;
            if (std::abs(r.mixedV[i] - r.originalV[i]) > lsb * 0.5) ++visibleSamples;
            input[i] = r.mixedV[i] / cfg.gain;
        }
        if (!starts.isEmpty() && !visibleSamples) r.warnings << QStringLiteral("注入幅度低于当前增益下的ADC量化分辨率");
    }
    QVector<int> detected;
    auto mixed = filtered(input, cfg.sampleRate, r.highpassHz, r.lowpassHz, r.thresholdUv * 1e-6, &detected, cfg.refractoryMs, cfg.filterOrder, cfg.notchHz);
    auto isolated = filtered(injected, cfg.sampleRate, r.highpassHz, r.lowpassHz, -1.0, nullptr, cfg.refractoryMs, cfg.filterOrder, cfg.notchHz);
    for (int i : detected) if (i >= r.evaluationStart) r.detectedSamples << i;
    r.backgroundUv.resize(n); r.mixedUv.resize(n); r.isolatedUv.resize(n); r.injectedInputUv.resize(n);
    for (int i = 0; i < n; ++i) {
        r.backgroundUv[i] = baseline[i] * 1e6; r.mixedUv[i] = mixed[i] * 1e6; r.isolatedUv[i] = isolated[i] * 1e6;
        r.injectedInputUv[i] = injected[i] * 1e6;
    }
    const int tolerance = qMax(2, qCeil(cfg.sampleRate * qMax(0.0006, cfg.widthMs * 0.0005)));
    const int tail = qCeil(cfg.sampleRate * 0.002);
    QVector<bool> used(r.detectedSamples.size(), false);
    double peakSum = 0;
    for (int start : starts) {
        const int end = qMin(n, start + length + tail);
        const int peak = int(std::min_element(isolated.cbegin() + start, isolated.cbegin() + end) - isolated.cbegin());
        r.injectedPeaks << peak; peakSum += std::abs(r.isolatedUv[peak]);
        int match = -1, distance = tolerance + 1;
        for (int j = 0; j < r.detectedSamples.size(); ++j) {
            const int delta = std::abs(r.detectedSamples[j] - peak);
            if (!used[j] && delta <= tolerance && delta < distance) { match = j; distance = delta; }
        }
        if (match >= 0) {
            ++r.matched; used[match] = true;
            for (int j : r.backgroundDetections) if (std::abs(j - peak) <= tolerance) { ++r.overlaps; break; }
        }
    }
    r.missed = starts.size() - r.matched;
    r.extra = r.detectedSamples.size() - r.matched;
    if (!starts.isEmpty() && r.backgroundRmsUv > 0)
        r.peakToNoise = peakSum / starts.size() / r.backgroundRmsUv;
    if (cfg.enabled && starts.size() < 3) r.warnings << QStringLiteral("注入事件不足3个，结论仅供参考");
    if (r.clipped) r.warnings << QStringLiteral("叠加后超出ADC量程，已模拟12-bit削顶");
    if (r.overlaps) r.warnings << QStringLiteral("部分命中与原背景候选重合，不能归因于注入");
    r.preSamples = qMax(2, qRound(cfg.sampleRate * 0.0006));
    const int post = qMax(3, qRound(cfg.sampleRate * qMax(0.0016, cfg.widthMs * 0.001)));
    if (!r.injectedPeaks.isEmpty()) {
        const int peak = r.injectedPeaks.first();
        if (peak >= r.preSamples && peak + post < n)
            r.templateUv = r.isolatedUv.mid(peak - r.preSamples, r.preSamples + post + 1);
    }
    // Extract only events produced by the detector, never windows selected by
    // the known injection schedule. Align to the local negative peak.
    for (int crossing : r.detectedSamples) {
        const int searchEnd = qMin(n, crossing + qMax(2, qCeil(cfg.sampleRate * cfg.widthMs * 0.0005)));
        const int peak = int(std::min_element(r.mixedUv.cbegin() + crossing, r.mixedUv.cbegin() + searchEnd) - r.mixedUv.cbegin());
        if (peak - r.preSamples < 0 || peak + post >= n) continue;
        r.alignedUv << r.mixedUv.mid(peak - r.preSamples, r.preSamples + post + 1);
        if (r.alignedUv.size() >= 32) break;
    }
    r.ok = true;
    return r;
}

QJsonObject spikeProbeJson(const SpikeProbeResult &r) {
    QJsonArray aligned; for (const auto &trace : r.alignedUv) aligned.append(doubles(trace));
    return {{"software_only", true}, {"hardware_stimulation", false}, {"ok", r.ok}, {"error", r.error},
        {"background_source", r.backgroundSource},
        {"template_model", "synthetic_two_gaussian_biphasic_not_measured_neuron"},
        {"width_definition", "full_template_duration_not_negative_peak_FWHM"},
        {"template_shape_normalized_time", QJsonObject{{"negative_center", 0.22}, {"negative_sigma", 0.06},
            {"positive_center", 0.52}, {"positive_sigma", 0.12}, {"positive_weight", 0.35}}},
        {"enabled", r.config.enabled}, {"sample_rate_hz", r.config.sampleRate}, {"gain", r.config.gain},
        {"input_negative_peak_uv", r.config.amplitudeUv}, {"width_ms", r.config.widthMs}, {"rate_hz", r.config.rateHz},
        {"threshold_sigma", r.config.thresholdSigma}, {"fixed_threshold_uv", r.thresholdUv},
        {"refractory_ms", r.config.refractoryMs},
        {"highpass_hz", r.highpassHz}, {"lowpass_hz", r.lowpassHz}, {"requested_lowpass_hz", r.config.lowpassHz},
        {"filter_order_per_section", r.config.filterOrder}, {"notch_hz", r.config.notchHz},
        {"filter", "causal_Butterworth_HP_then_LP_optional_notch"},
        {"background_rms_uv", r.backgroundRmsUv}, {"filtered_peak_to_noise_ratio", r.peakToNoise},
        {"matched", r.matched}, {"missed", r.missed}, {"extra_candidates_not_ground_truth_false_positives", r.extra},
        {"background_overlap_hits", r.overlaps}, {"clipped_samples", r.clipped},
        {"warnings", QJsonArray::fromStringList(r.warnings)}, {"evaluation_start_sample", r.evaluationStart},
        {"injected_filtered_peak_samples", indices(r.injectedPeaks)}, {"detected_samples", indices(r.detectedSamples)},
        {"background_detected_samples", indices(r.backgroundDetections)},
        {"injection_start_samples", indices(r.injectionStarts)},
        {"injected_unfiltered_input_uv", doubles(r.injectedInputUv)},
        {"isolated_filtered_input_uv", doubles(r.isolatedUv)},
        {"original_adc_v", doubles(r.originalV)}, {"software_mixed_adc_v", doubles(r.mixedV)},
        {"background_filtered_input_uv", doubles(r.backgroundUv)}, {"mixed_filtered_input_uv", doubles(r.mixedUv)},
        {"aligned_input_uv", aligned}, {"alignment_pre_samples", r.preSamples},
        {"alignment", "actual_detector_candidates_local_negative_peak_not_injection_schedule"}};
}
} // namespace ccv2
