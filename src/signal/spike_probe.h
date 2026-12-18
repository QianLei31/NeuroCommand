#pragma once
#include <QJsonObject>
#include <QStringList>
#include <QVector>

namespace ccv2 {
struct SpikeProbeConfig {
    bool enabled = true;
    double sampleRate = 20000;
    double gain = 60;
    double amplitudeUv = 150;
    double widthMs = 1.6;
    double rateHz = 10;
    double thresholdSigma = 4.5;
    double refractoryMs = 2.0;
    double highpassHz = 300, lowpassHz = 6000;
    int filterOrder = 2, notchHz = 0;
};

struct SpikeProbeResult {
    QJsonObject backgroundSource;
    SpikeProbeConfig config;
    bool ok = false;
    QString error;
    QStringList warnings;
    int evaluationStart = 0;
    int matched = 0, missed = 0, extra = 0, overlaps = 0, clipped = 0;
    double backgroundRmsUv = 0, thresholdUv = 0, peakToNoise = 0;
    double highpassHz = 300, lowpassHz = 6000;
    QVector<double> originalV, mixedV, backgroundUv, mixedUv, isolatedUv, injectedInputUv;
    QVector<int> injectionStarts;
    QVector<int> injectedPeaks, detectedSamples, backgroundDetections;
    QVector<QVector<double>> alignedUv;
    QVector<double> templateUv;
    int preSamples = 0;
};

// A software-only experiment on a copy of an ADC record. Reuses the real
// SpikeProcessor filter/detector; never touches a device or the saved record.
SpikeProbeResult evaluateSpikeProbe(const QVector<float> &adcVolts, const SpikeProbeConfig &config);
QJsonObject spikeProbeJson(const SpikeProbeResult &result);
} // namespace ccv2
