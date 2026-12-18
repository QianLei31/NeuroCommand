#include "service/chip_diagnostics.h"
#include "core/constants.h"
#include "signal/sndr_calculator.h"
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QNetworkProxy>
#include <QTcpSocket>
#include <QtEndian>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <limits>

namespace ccv2 {

ProbeBackground prepareProbeBackground(const QVector<NoiseDiagnosticRow> &rows,
        const NoiseDiagnosticOptions &options, int lane, int mode) {
    ProbeBackground result;
    auto fail = [&](const QString &message) { result.volts.clear(); result.error = message; return result; };
    if (lane < 0 || lane >= rows.size() || mode < 0 || mode > 2)
        return fail(QStringLiteral("Invalid background selection"));
    const auto &source = rows[lane];
    if (source.severity >= 3 || source.probeVolts.isEmpty() || !source.inputGainKnown ||
        !std::isfinite(source.gain) || source.gain <= 0)
        return fail(QStringLiteral("No valid input-equivalent background"));
    result.metadata = {{"mode", mode == 0 ? "original_channel" : mode == 1 ? "population_median_rms" : "population_mean_rms"},
        {"shape_source_lane", lane}, {"normalized_background", mode != 0},
        {"source_first_lane_sample", double(source.probeFirstSample)},
        {"band_low_hz", options.bandLow}, {"band_high_hz", options.bandHigh}};
    if (mode == 0) { result.volts = source.probeVolts; return result; }
    if (!options.validationError().isEmpty() || source.probeVolts.size() < options.fftSize)
        return fail(QStringLiteral("Invalid background bandwidth or record length"));
    QVector<double> rms;
    double sum = 0;
    for (const auto &row : rows) {
        if (row.severity >= 3 || !row.samples || !row.windows || !row.inputGainKnown ||
            !std::isfinite(row.inputRms) || row.inputRms <= 0) continue;
        rms << row.inputRms; sum += row.inputRms;
    }
    if (rms.isEmpty()) return fail(QStringLiteral("No valid population noise statistics"));
    std::sort(rms.begin(), rms.end());
    const int n = rms.size();
    const double median = n % 2 ? rms[n / 2] : (rms[n / 2 - 1] + rms[n / 2]) * 0.5;
    const double mean = sum / n;
    const double target = mode == 1 ? median : mean;
    // Calibrate the actual retained waveform, not the full-capture estimator.
    // Spread Hann windows across the probe so bursts near its end are represented.
    auto bandRms = [&](const QVector<float> &volts) {
        const int windows = qMin(8, int(volts.size() / options.fftSize));
        double power = 0;
        const double df = options.laneRate() / options.fftSize;
        for (int w = 0; w < windows; ++w) {
            const int start = windows == 1 ? 0 : int((volts.size() - options.fftSize) * w / (windows - 1));
            QVector<double> block(options.fftSize);
            for (int i = 0; i < block.size(); ++i) block[i] = volts[start + i];
            const auto psd = noisePowerSpectrum(block, options.laneRate());
            for (int k = 0; k < psd.size(); ++k)
                if (k * df >= options.bandLow && k * df <= options.bandHigh) power += psd[k] * df;
        }
        return std::sqrt(power / windows) / source.gain;
    };
    const double originalRms = bandRms(source.probeVolts);
    if (!std::isfinite(originalRms) || originalRms <= 0) return fail(QStringLiteral("Background has no in-band power"));
    double dc = 0;
    for (float v : source.probeVolts) { if (!std::isfinite(v)) return fail(QStringLiteral("Invalid background sample")); dc += v; }
    dc /= source.probeVolts.size();
    double scale = target / originalRms, achieved = 0;
    double lowScale = 0, highScale = scale * 2, bestError = std::numeric_limits<double>::infinity();
    double bestScale = 0, bestRms = 0;
    QVector<float> candidate(source.probeVolts.size());
    constexpr double lsb = kAdcVoltsPerCode;
    // Quantization makes proportional correction oscillate around code steps.
    // Bracket the scale and retain the closest attainable RMS instead.
    for (int pass = 0; pass < 24; ++pass) {
        for (int i = 0; i < candidate.size(); ++i) {
            const double v = 0.9 + (source.probeVolts[i] - dc) * scale;
            if (!std::isfinite(v) || v < 0 || v > 4095 * lsb)
                return fail(QStringLiteral("Normalized background exceeds ADC range"));
            candidate[i] = float(qRound(v / lsb) * lsb);
        }
        achieved = bandRms(candidate);
        if (!std::isfinite(achieved)) return fail(QStringLiteral("Invalid normalized noise power"));
        const double error = std::abs(achieved / target - 1);
        if (error < bestError) { result.volts = candidate; bestError = error; bestScale = scale; bestRms = achieved; }
        if (error < 0.002) break;
        if (achieved < target) lowScale = scale; else highScale = scale;
        scale = (lowScale + highScale) * 0.5;
    }
    if (bestRms <= 0) return fail(QStringLiteral("Noise floor below ADC resolution"));
    result.metadata["population_included"] = n;
    result.metadata["population_excluded"] = rows.size() - n;
    result.metadata["population_median_uv"] = median * 1e6;
    result.metadata["population_arithmetic_mean_uv"] = mean * 1e6;
    result.metadata["target_rms_uv"] = target * 1e6;
    result.metadata["achieved_rms_uv"] = bestRms * 1e6;
    result.metadata["relative_target_error"] = bestError;
    result.metadata["shape_scale"] = bestScale;
    result.metadata["dc_output_v"] = 0.9;
    result.metadata["estimator"] = "up_to_8_spread_Hann_windows_on_retained_probe";
    result.metadata["construction"] = "selected_channel_AC_scaled_then_ADC_quantized_not_cross_channel_waveform_average";
    return result;
}

MeasuredNoiseFileResult readMeasuredNoiseFile(const QString &path,
        const std::shared_ptr<std::atomic_bool> &cancel) {
    MeasuredNoiseFileResult out;
    auto fail = [&](const QString &error) { out.data.reset(); out.error = error; return out; };
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return fail(file.errorString());
    const auto header = file.read(12);
    if (header.size() != 12 || header.left(8) != "NLNOISE1") return fail(QStringLiteral("Invalid measured-noise header"));
    const auto size = qFromLittleEndian<quint32>(reinterpret_cast<const uchar *>(header.constData() + 8));
    if (!size || size > 65536) return fail(QStringLiteral("Invalid metadata length"));
    QJsonParseError parse;
    out.provenance = QJsonDocument::fromJson(file.read(size), &parse).object();
    if (parse.error != QJsonParseError::NoError) return fail(parse.errorString());
    const auto &meta = out.provenance;
    const double count = meta.value("frames").toDouble();
    NoiseDiagnosticOptions options;
    options.frameRate = meta.value("sample_rate_hz").toDouble();
    options.calibratedGain = meta.value("gain").toDouble();
    if (meta.value("schema").toString() != "nl-measured-noise-v1" || meta.value("channels").toInt() != 256 ||
        meta.value("encoding").toString() != "u16le_adc12_frame_major" ||
        !std::isfinite(count) || count < 8192 || count > 1000000 || std::floor(count) != count ||
        !std::isfinite(options.frameRate) || options.frameRate < 12000 || options.frameRate > 65536 ||
        !std::isfinite(options.calibratedGain) || options.calibratedGain <= 0 || options.calibratedGain > 10000)
        return fail(QStringLiteral("Unsupported measured-noise metadata"));
    const qint64 frames = qint64(count);
    if (file.size() - file.pos() != frames * 512) return fail(QStringLiteral("Truncated or oversized measured-noise payload"));
    // Avoid a floating-point ceil adding a phantom final frame.
    options.seconds = count / options.frameRate;
    if (std::ceil(options.seconds * options.frameRate) > count)
        options.seconds = std::nextafter(options.seconds, 0.0);
    options.fftSize = 4096;
    options.noExcitationConfirmed = meta.value("no_excitation_confirmed").toBool();
    if (!options.validationError().isEmpty()) return fail(options.validationError());
    out.data = std::make_shared<NoiseDiagnosticAccumulator>(options);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray frame(1024, '\0');
    for (qint64 index = 0; index < frames;) {
        if (cancel && cancel->load()) return fail(QStringLiteral("Cancelled"));
        const qint64 n = qMin(qint64(256), frames - index);
        const auto block = file.read(n * 512);
        if (block.size() != n * 512) return fail(QStringLiteral("Read error in measured-noise payload"));
        hash.addData(block);
        const auto *bytes = reinterpret_cast<const uchar *>(block.constData());
        for (int i = 0; i < n; ++i, ++index) {
            for (int ch = 0; ch < 256; ++ch) {
                const quint16 code = qFromLittleEndian<quint16>(bytes + (i * 256 + ch) * 2);
                if (code > 4095) return fail(QStringLiteral("ADC code outside 12-bit range"));
                qToLittleEndian<quint32>(code, reinterpret_cast<uchar *>(frame.data()) + ch * 4);
            }
            if (!out.data->addFrame(frame.constData(), index)) return fail(QStringLiteral("Frame count mismatch"));
        }
    }
    if (QString::fromLatin1(hash.result().toHex()) != meta.value("payload_sha256").toString())
        return fail(QStringLiteral("Measured-noise checksum mismatch"));
    if (!out.data->finished()) return fail(QStringLiteral("Incomplete measured-noise record"));
    out.data->finalize({});
    return out;
}

bool decodeRegisterReply(const QByteArray &reply, int opcode, int address,
                         quint16 *value, quint8 *dHp, QString *error) {
    auto fail = [error](const QString &reason) { if (error) *error = reason; return false; };
    if (reply.size() != 12 && reply.size() != 4100)
        return fail(QStringLiteral("SPI reply length is not 12 or 4100"));
    const auto *p = reinterpret_cast<const uchar *>(reply.constData());
    if (qFromLittleEndian<quint32>(p) != 3)
        return fail(QStringLiteral("SPI header != 3"));
    const quint32 word = qFromLittleEndian<quint32>(p + 8);
    if (((word >> 26) & 63) != quint32(opcode) || ((word >> 16) & 1023) != quint32(address))
        return fail(QStringLiteral("MISO opcode/address mismatch: 0x%1").arg(word, 8, 16, QLatin1Char('0')));
    if (value) *value = opcode == 1 ? ((word >> 4) & 0xfff) : (word & 0xffff);
    if (dHp) *dHp = word & 15;
    return true;
}

RegisterScanWorker::RegisterScanWorker(QString host, int port, int bytes, int passes, QObject *parent)
    : QThread(parent), rows(256), m_host(std::move(host)), m_port(port),
      m_replyBytes(bytes), m_passes(passes) {}

void RegisterScanWorker::run() {
    if ((m_replyBytes != 12 && m_replyBytes != 4100) || m_passes < 1 || m_passes > 2) {
        error = QStringLiteral("Invalid SPI profile"); return;
    }
    QTcpSocket socket;
    socket.setProxy(QNetworkProxy::NoProxy);
    socket.connectToHost(m_host, m_port);
    QElapsedTimer timer;
    timer.start();
    while (!m_cancel && socket.state() != QAbstractSocket::ConnectedState && timer.elapsed() < timeoutMs) {
        socket.waitForConnected(50);
        if (socket.state() == QAbstractSocket::UnconnectedState) break;
    }
    if (socket.state() != QAbstractSocket::ConnectedState) {
        error = m_cancel ? QStringLiteral("Cancelled") : socket.errorString(); return;
    }
    socket.setReadBufferSize(8192);
    socket.setSocketOption(QAbstractSocket::LowDelayOption, 1);
    QElapsedTimer lastCommand;
    auto transact = [&](quint32 command, QByteArray &reply) {
        while (lastCommand.isValid() && lastCommand.elapsed() < commandSpacingMs && !m_cancel)
            QThread::msleep(5);
        if (m_cancel) { error = QStringLiteral("Cancelled"); return false; }
        const QByteArray wire = "spi" + QByteArray::number(command, 16).rightJustified(8, '0');
        lastCommand.start();
        if (socket.write(wire) != wire.size()) { error = socket.errorString(); return false; }
        timer.restart();
        while (socket.bytesToWrite() && !m_cancel && timer.elapsed() < timeoutMs)
            socket.waitForBytesWritten(50);
        reply.clear();
        timer.restart();
        while (reply.size() < m_replyBytes && !m_cancel && timer.elapsed() < timeoutMs) {
            reply += socket.read(m_replyBytes - reply.size());
            if (reply.size() == m_replyBytes) break;
            if (socket.state() != QAbstractSocket::ConnectedState) break;
            socket.waitForReadyRead(50);
        }
        if (m_cancel || reply.size() != m_replyBytes) {
            error = m_cancel ? QStringLiteral("Cancelled") :
                QStringLiteral("SPI incomplete reply: %1/%2 bytes; check explicit firmware profile")
                    .arg(reply.size()).arg(m_replyBytes);
            return false;
        }
        if (qFromLittleEndian<quint32>(reinterpret_cast<const uchar *>(reply.constData())) != 3) {
            error = QStringLiteral("SPI reply header mismatch; scan stopped, no automatic recovery writes");
            return false;
        }
        return true;
    };
    int done = 0;
    for (int pass = 0; pass < m_passes; ++pass) {
        for (int ch = 0; ch < 256; ++ch) {
            auto &row = rows[ch];
            quint16 rec = 0, dac = 0;
            quint8 hp = 0;
            QByteArray response, ignored, recReply, dacReply;
            for (int opcode : {1, 3}) {
                if (!transact(0, ignored) || !transact((quint32(opcode) << 26) | (quint32(ch) << 16), ignored) ||
                    !transact(0, response)) { row.error = error; return; }
                quint16 value = 0;
                quint8 dhp = 0;
                if (!decodeRegisterReply(response, opcode, ch, &value, &dhp, &error)) {
                    row.error = error; return;
                }
                if (opcode == 1) { rec = value; hp = dhp; recReply = response; }
                else { dac = value; dacReply = response; }
                emit progress(++done, m_passes * 512);
            }
            if (pass == 0) { row.firstRecReply = recReply; row.firstDacReply = dacReply; }
            row.stable = pass > 0 && row.rec == rec && (row.dac & 0xfffe) == (dac & 0xfffe);
            row.rec = rec; row.dac = dac; row.dHp = hp;
            row.recReply = recReply; row.dacReply = dacReply; row.valid = true;
            row.readUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        }
    }
    complete = true;
}

QString NoiseDiagnosticOptions::validationError() const {
    if (!std::isfinite(frameRate) || frameRate < 1 || frameRate > 200000 ||
        !std::isfinite(seconds) || seconds < 1 || seconds > 30)
        return QStringLiteral("Invalid frame rate or duration");
    if (fftSize != 1024 && fftSize != 2048 && fftSize != 4096)
        return QStringLiteral("FFT must be 1024, 2048 or 4096");
    if (!std::isfinite(bandLow) || !std::isfinite(bandHigh) ||
        bandLow < 0 || bandLow >= bandHigh || bandHigh > laneRate() / 2)
        return QStringLiteral("Noise band must satisfy 0 <= low < high <= lane Fs/2 (TDM Fs/8)");
    if (std::ceil(bandLow * fftSize / laneRate()) > std::floor(bandHigh * fftSize / laneRate()))
        return QStringLiteral("Noise band contains no FFT bins");
    if (seconds * laneRate() < 2 * fftSize)
        return QStringLiteral("Duration must contain at least two FFT windows per lane");
    if (!std::isfinite(calibratedGain) || calibratedGain < 0 ||
        !std::isfinite(inputLimitUv) || inputLimitUv < 0)
        return QStringLiteral("Invalid gain or noise limit");
    return {};
}

NoiseDiagnosticAccumulator::NoiseDiagnosticAccumulator(const NoiseDiagnosticOptions &o)
    : rows(o.tdm ? 1024 : 256), options(o), m_fft(rows.size()),
      m_firstMean(rows.size()), m_lastMean(rows.size()), m_firstCount(rows.size()),
      m_lastCount(rows.size()), m_targetFrames(qint64(std::ceil(o.frameRate * o.seconds))) {
    m_windowStride = qMax(1, int(o.seconds * o.laneRate() / o.fftSize / 8));
    // Up to one second per lane, with a shared 64 MiB ceiling regardless of
    // capture duration. Float storage is ample for the original 12-bit values.
    m_probeLimit = qMin(qCeil(o.laneRate()), int((64 * 1024 * 1024) / (sizeof(float) * rows.size())));
    for (auto &row : rows) row.probeVolts.reserve(m_probeLimit);
    for (auto &buffer : m_fft) buffer.reserve(o.fftSize);
}

bool NoiseDiagnosticAccumulator::finished() const { return frames >= m_targetFrames; }

void NoiseDiagnosticAccumulator::discontinuity() {
    ++gaps;
    for (auto &buffer : m_fft) buffer.clear();
}

bool NoiseDiagnosticAccumulator::addFrame(const char *frame, qint64 sourceFrame) {
    if (finished()) return false;
    bool discontinuous = m_expectedFrame >= 0 && sourceFrame != m_expectedFrame;
    m_expectedFrame = sourceFrame + 1;
    const auto *p = reinterpret_cast<const uchar *>(frame);
    const quint32 ts = qFromLittleEndian<quint32>(p) >> 12;
    if (options.checkTimestamp) {
        if (m_timestampPrimed && ((ts - m_prevTimestamp) & (options.wordBytes == 2 && !options.groupedTag20 ? 0xfu : 0xfffffu)) != 1) {
            ++timestampErrors; discontinuous = true;
        }
        m_prevTimestamp = ts; m_timestampPrimed = true;
    }
    if (discontinuous) discontinuity();
    const int phase = int((sourceFrame % 4 + 4) % 4);
    for (int adc = 0; adc < 256; ++adc) {
        const quint32 raw = qFromLittleEndian<quint32>(p + adc * 4);
        if (options.checkTimestamp && (raw >> 12) != ts) ++timestampErrors;
        const int lane = options.tdm ? adc * 4 + phase : adc;
        auto &r = rows[lane];
        const int code = raw & 0xfff;
        const double v = code * kAdcVoltsPerCode;
        if (code <= 1 || code >= 4094) ++r.clipped;
        ++r.samples;
        const double delta = v - r.mean;
        r.mean += delta / r.samples;
        r.m2 += delta * (v - r.mean);
        r.minimum = qMin(r.minimum, v); r.maximum = qMax(r.maximum, v);
        if (r.preview.size() < 1024) r.preview.append(v);
        if (r.probeVolts.size() < m_probeLimit) r.probeVolts.append(float(v));
        else r.probeVolts[r.probeNext] = float(v);
        if (++r.probeNext == m_probeLimit) r.probeNext = 0;
        if (frames < m_targetFrames / 4) { m_firstMean[lane] += v; ++m_firstCount[lane]; }
        if (frames >= 3 * m_targetFrames / 4) { m_lastMean[lane] += v; ++m_lastCount[lane]; }
        auto &buffer = m_fft[lane];
        const qint64 index = r.samples - 1;
        if ((index / options.fftSize) % m_windowStride == 0 && r.windows < 8) {
            // Start only at a known block boundary, also after any discontinuity.
            if (buffer.isEmpty() && index % options.fftSize != 0) continue;
            buffer.append(v);
            if (buffer.size() == options.fftSize) {
                const auto psd = noisePowerSpectrum(buffer, options.laneRate());
                if (r.psd.isEmpty()) r.psd.fill(0, psd.size());
                for (int k = 0; k < psd.size(); ++k) r.psd[k] += psd[k];
                ++r.windows;
                buffer.clear();
            }
        } else buffer.clear();
    }
    ++frames;
    return true;
}

void NoiseDiagnosticAccumulator::finalize(const QVector<RegisterReadback> &registers) {
    const double df = options.laneRate() / options.fftSize;
    for (int lane = 0; lane < rows.size(); ++lane) {
        auto &r = rows[lane];
        if (r.probeVolts.size() == m_probeLimit && r.probeNext > 0)
            std::rotate(r.probeVolts.begin(), r.probeVolts.begin() + r.probeNext, r.probeVolts.end());
        r.probeFirstSample = r.samples - r.probeVolts.size();
        r.probeNext = 0;
        const int adc = options.tdm ? lane / 4 : lane;
        const bool haveRec = adc < registers.size() && registers[adc].valid;
        r.inputGainKnown = options.calibratedGain > 0 || haveRec;
        r.gain = options.calibratedGain > 0 ? options.calibratedGain :
                 (haveRec ? registers[adc].nominalGain() : 1.0);
        r.severity = r.samples ? 1 : 3;
        if (!r.samples) { r.issues << QStringLiteral("无数据"); continue; }
        r.acRms = std::sqrt(qMax(0.0, r.m2 / r.samples));
        double power = 0, peak = 0;
        for (int k = 0; k < r.psd.size(); ++k) {
            r.psd[k] /= qMax(1, r.windows);
            if (k * df >= options.bandLow && k * df <= options.bandHigh) {
                power += r.psd[k] * df;
                peak = qMax(peak, r.psd[k] * df);
            }
        }
        r.bandRms = std::sqrt(power);
        r.inputRms = r.bandRms / r.gain;
        if (m_firstCount[lane] && m_lastCount[lane])
            r.drift = m_lastMean[lane] / m_lastCount[lane] - m_firstMean[lane] / m_firstCount[lane];
        if (r.windows < 2) { r.severity = 3; r.issues << QStringLiteral("频谱段数不足"); }
        if (r.minimum == r.maximum) { r.severity = 3; r.issues << QStringLiteral("恒定码，不能判低噪声"); }
        if (r.clipped) r.issues << QStringLiteral("触轨/饱和");
        if (std::abs(r.drift) > qMax(0.005, 5 * r.bandRms)) r.issues << QStringLiteral("直流漂移");
        if (power > 0 && peak / power > 0.45) r.issues << QStringLiteral("窄带峰/疑似外部信号");
        if (!r.inputGainKnown) r.issues << QStringLiteral("未设置输入折合增益，仅统计ADC输出");
        if (haveRec) {
            if (!(registers[adc].rec & 0x800)) r.issues << QStringLiteral("RST保持，仅读出残余");
            if (registers[adc].rec & 0x400) r.issues << QStringLiteral("REC关闭");
            if (registers[adc].stimulationActive()) r.issues << QStringLiteral("刺激输出未禁用");
        }
        if (!options.noExcitationConfirmed) r.issues << QStringLiteral("输入无激励未确认");
        if (r.inputGainKnown && options.inputLimitUv > 0 && r.inputRms * 1e6 > options.inputLimitUv)
            r.issues << QStringLiteral("超过输入折合限值");
        if (gaps || timestampErrors) { r.severity = 3; r.issues << QStringLiteral("采集连续性异常"); }
        if (!r.issues.isEmpty()) r.severity = qMax(r.severity, 2);
    }
    // Compare only channels with the same REC configuration and TDM phase.
    QMap<int, QVector<double>> cohorts;
    for (int lane = 0; lane < rows.size(); ++lane) {
        const int adc = options.tdm ? lane / 4 : lane;
        if (adc >= registers.size() || !registers[adc].valid || rows[lane].severity == 3) continue;
        const int key = registers[adc].rec * 4 + (options.tdm ? lane % 4 : 0);
        cohorts[key].append(rows[lane].bandRms);
    }
    for (auto &values : cohorts) std::sort(values.begin(), values.end());
    for (int lane = 0; lane < rows.size(); ++lane) {
        const int adc = options.tdm ? lane / 4 : lane;
        if (adc >= registers.size() || !registers[adc].valid) continue;
        const auto values = cohorts.value(registers[adc].rec * 4 + (options.tdm ? lane % 4 : 0));
        if (values.size() >= 8 && values[values.size() / 2] > 0 &&
            rows[lane].bandRms > values[values.size() / 2] * 3) {
            rows[lane].issues << QStringLiteral("同配置组噪声>中位数3倍");
            rows[lane].severity = qMax(rows[lane].severity, 2);
        }
    }
}

NoiseDiagnosticWorker::NoiseDiagnosticWorker(NoiseDiagnosticOptions options,
        QVector<RegisterReadback> registers, std::shared_ptr<ThreadSafeQueue<QByteArray>> queue,
        quint64 epoch, QObject *parent)
    : QThread(parent), result(options), m_registers(std::move(registers)),
      m_queue(std::move(queue)), m_epoch(epoch) {}

void NoiseDiagnosticWorker::cancel() { m_cancel.store(true); m_queue->wakeAll(); }

void NoiseDiagnosticWorker::run() {
    error = result.options.validationError();
    if (!error.isEmpty()) return;
    QElapsedTimer elapsed, lastData, progressClock;
    elapsed.start(); lastData.start(); progressClock.start();
    while (!m_cancel && !result.finished()) {
        QByteArray bytes;
        StreamBlockInfo info;
        qint64 dropped = 0;
        if (m_queue->pop(bytes, 50, &dropped, &info)) {
            if (info.epoch != m_epoch || bytes.size() % 1024 ||
                info.frameIndices.size() != bytes.size() / 1024) {
                error = QStringLiteral("Stream epoch/frame metadata changed"); break;
            }
            // After the first frame, the shared source coordinates identify the
            // same eviction. Do not count it again as a second discontinuity.
            if (dropped && !result.frames) result.discontinuity();
            for (int offset = 0; offset < bytes.size() && !m_cancel && !result.finished(); offset += 1024)
                result.addFrame(bytes.constData() + offset, info.frameIndices[offset / 1024]);
            lastData.restart();
        }
        if (lastData.elapsed() > 5000) { error = QStringLiteral("No stream data for 5 seconds"); break; }
        if (elapsed.elapsed() > qMax(15000.0, result.options.seconds * 3000 + 5000)) {
            error = QStringLiteral("Acquisition timed out before target sample count"); break;
        }
        if (progressClock.elapsed() >= 200) {
            emit progress(qMin(100, int(100 * result.frames / (result.options.frameRate * result.options.seconds))));
            progressClock.restart();
        }
    }
    if (m_cancel) error = QStringLiteral("Cancelled");
    complete = result.finished() && error.isEmpty();
    result.finalize(m_registers);
}

QJsonObject registerReadbackJson(int adc, const RegisterReadback &r) {
    return {{"adc", adc}, {"valid", r.valid}, {"stable_second_pass", r.stable},
            {"rec", r.rec}, {"d_hp", r.dHp}, {"dac_known", r.dac & 0xfffe},
            {"dac_readable_mask", 65534}, {"cb_ok", int(r.dac & 1)},
            {"dac_amplitude_lsb", QJsonValue()}, {"ct_readback", "unsupported_unverified"},
            {"error", r.error}, {"read_utc", r.readUtc}, {"rec_reply_hex", QString::fromLatin1(r.recReply.toHex())},
            {"dac_reply_hex", QString::fromLatin1(r.dacReply.toHex())},
            {"first_rec_reply_hex", QString::fromLatin1(r.firstRecReply.toHex())},
            {"first_dac_reply_hex", QString::fromLatin1(r.firstDacReply.toHex())}};
}

QJsonObject noiseDiagnosticJson(int lane, const NoiseDiagnosticRow &r, bool tdm) {
    QJsonArray psd, preview;
    for (double v : r.psd) psd.append(v);
    for (double v : r.preview) preview.append(v);
    return {{"lane", lane}, {"adc", tdm ? lane / 4 : lane}, {"relative_phase", tdm ? lane % 4 : -1},
            {"samples", double(r.samples)}, {"windows", r.windows}, {"mean_v", r.mean},
            {"ac_rms_v", r.acRms}, {"band_rms_output_v", r.bandRms},
            {"band_rms_input_v", r.inputGainKnown ? QJsonValue(r.inputRms) : QJsonValue()},
            {"gain", r.inputGainKnown ? QJsonValue(r.gain) : QJsonValue()}, {"input_gain_known", r.inputGainKnown}, {"drift_v", r.drift},
            {"min_v", r.minimum}, {"max_v", r.maximum}, {"clipped", double(r.clipped)},
            {"severity", r.severity}, {"issues", QJsonArray::fromStringList(r.issues)},
            {"psd_v2_per_hz", psd}, {"raw_preview_v", preview}, {"spike_probe_retained_samples", r.probeVolts.size()},
            {"spike_probe_first_lane_sample", double(r.probeFirstSample)}};
}
} // namespace ccv2
