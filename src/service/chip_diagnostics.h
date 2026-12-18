#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QThread>
#include <QVector>
#include <atomic>
#include <memory>
#include "core/threadsafe_queue.h"

namespace ccv2 {

struct RegisterReadback {
    quint16 rec = 0, dac = 0;
    quint8 dHp = 0;
    bool valid = false, stable = false;
    QByteArray recReply, dacReply, firstRecReply, firstDacReply;
    QString error;
    QString readUtc;
    double nominalGain() const { return (rec & 0x20) ? 60.0 : 180.0; }
    bool stimulationActive() const { return !(dac & 0x8000); }
};

// The supported firmware profiles differ in padding, not in the MISO location.
bool decodeRegisterReply(const QByteArray &reply, int opcode, int address,
                         quint16 *value, quint8 *dHp, QString *error);

class RegisterScanWorker : public QThread {
    Q_OBJECT
public:
    RegisterScanWorker(QString host, int port, int replyBytes, int passes,
                       QObject *parent = nullptr);
    void cancel() { m_cancel.store(true); }
    QVector<RegisterReadback> rows;
    QString error;
    bool complete = false;
    // Injectable timing only for loopback tests. Production always uses 50 ms.
    int commandSpacingMs = 50;
    int timeoutMs = 2500;
signals:
    void progress(int done, int total);
protected:
    void run() override;
private:
    QString m_host;
    int m_port, m_replyBytes, m_passes;
    std::atomic_bool m_cancel{false};
};

struct NoiseDiagnosticOptions {
    double frameRate = 20000, seconds = 4, bandLow = 200, bandHigh = 5000;
    int fftSize = 2048;
    bool tdm = false;
    int wordBytes = 4; bool groupedTag20 = false;
    bool checkTimestamp = false; // Only enable for firmware with a shared +1 frame counter.
    bool noExcitationConfirmed = false;
    double calibratedGain = 0; // 0 means nominal REC gain; never a measured gain.
    double inputLimitUv = 0;   // 0 means no absolute acceptance threshold.
    double laneRate() const { return frameRate / (tdm ? 4.0 : 1.0); }
    QString validationError() const;
};

struct NoiseDiagnosticRow {
    qint64 samples = 0, clipped = 0;
    int windows = 0;
    double mean = 0, m2 = 0, minimum = 1.8, maximum = 0;
    double acRms = 0, bandRms = 0, inputRms = 0, gain = 1, drift = 0;
    bool inputGainKnown = false;
    int severity = 0; // 0 not measured, 1 measured, 2 warning, 3 invalid
    QStringList issues;
    QVector<double> preview, psd;
    QVector<float> probeVolts; // Continuous raw window for software spike injection only.
    int probeNext = 0;
    qint64 probeFirstSample = 0;
};

// Bounded storage: one FFT buffer + spectrum + 1024-point preview per lane.
// The full raw recording is never retained in RAM.
class NoiseDiagnosticAccumulator {
public:
    explicit NoiseDiagnosticAccumulator(const NoiseDiagnosticOptions &options);
    bool addFrame(const char *frame, qint64 sourceFrame);
    void discontinuity();
    void finalize(const QVector<RegisterReadback> &registers);
    QVector<NoiseDiagnosticRow> rows;
    qint64 frames = 0, gaps = 0, timestampErrors = 0;
    bool finished() const;
    const NoiseDiagnosticOptions options;
private:
    QVector<QVector<double>> m_fft;
    QVector<double> m_firstMean, m_lastMean;
    QVector<qint64> m_firstCount, m_lastCount;
    qint64 m_expectedFrame = -1, m_targetFrames;
    quint32 m_prevTimestamp = 0;
    bool m_timestampPrimed = false;
    int m_windowStride = 1;
    int m_probeLimit = 0;
};

class NoiseDiagnosticWorker : public QThread {
    Q_OBJECT
public:
    NoiseDiagnosticWorker(NoiseDiagnosticOptions options,
                          QVector<RegisterReadback> registers,
                          std::shared_ptr<ThreadSafeQueue<QByteArray>> queue,
                          quint64 epoch, QObject *parent = nullptr);
    void cancel();
    NoiseDiagnosticAccumulator result;
    QString error;
    bool complete = false;
signals:
    void progress(int percent);
protected:
    void run() override;
private:
    QVector<RegisterReadback> m_registers;
    std::shared_ptr<ThreadSafeQueue<QByteArray>> m_queue;
    quint64 m_epoch;
    std::atomic_bool m_cancel{false};
};

struct MeasuredNoiseFileResult {
    std::shared_ptr<NoiseDiagnosticAccumulator> data;
    QJsonObject provenance;
    QString error;
};
struct ProbeBackground {
    QVector<float> volts;
    QJsonObject metadata;
    QString error;
};
// mode: 0 original channel, 1 population median RMS, 2 arithmetic mean RMS.
ProbeBackground prepareProbeBackground(const QVector<NoiseDiagnosticRow> &rows,
    const NoiseDiagnosticOptions &options, int lane, int mode);
MeasuredNoiseFileResult readMeasuredNoiseFile(const QString &path,
    const std::shared_ptr<std::atomic_bool> &cancel = {});

QJsonObject registerReadbackJson(int adc, const RegisterReadback &row);
QJsonObject noiseDiagnosticJson(int lane, const NoiseDiagnosticRow &row, bool tdm);
} // namespace ccv2
