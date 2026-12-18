#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QDir>
#include <QCryptographicHash>
#include <QFile>
#include <QFontDatabase>
#include <QMainWindow>
#include <QMenu>
#include <QJsonDocument>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTableWidget>
#include <QTabBar>
#include <QDialogButtonBox>
#include <QMouseEvent>
#include <QSpinBox>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QToolButton>
#include <QDialog>
#include <QTabWidget>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtEndian>
#include <cmath>
#include <complex>
#include <iostream>
#include <random>
#include <limits>
#include "config/config_manager.h"
#include "core/network_state.h"
#include "service/chip_diagnostics.h"
#include "service/dummy_stream_server.h"
#include "service/session_hub.h"
#include "service/register_verification.h"
#include "signal/sndr_calculator.h"
#include "theme/theme_manager.h"
#include "ui/chip_diagnostics_panel.h"
#include "ui/spike_panel.h"
#include "ui/sweep_plot_panel.h"
#include "ui/widgets/spike_detail_window.h"
#include "ui/widgets/spike_grid_view.h"
#include "ui/widgets/sweep_waveform_view.h"
#include "ui/widgets/observation_window.h"
#include "core/tdm_context.h"
#include "core/observation_group.h"
#include "core/channel_routing.h"
#include "ui/waveform_widget.h"

using namespace ccv2;
constexpr double pi = 3.14159265358979323846;
static bool check(bool condition, const char *message) {
    if (!condition) std::cerr << "FAIL: " << message << '\n';
    return condition;
}
template<class Predicate> bool spinUntil(Predicate predicate, int ms) {
    QElapsedTimer timer; timer.start();
    while (!predicate() && timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10); QThread::msleep(1);
    }
    QCoreApplication::processEvents(); return predicate();
}

class SpiMock : public QTcpServer {
public:
    int replyBytes = 4100, commands = 0, connections = 0, dacReads = 0;
    bool mismatch = false, truncated = false, changingRec = false, illegalCommand = false;
    quint32 pendingWord = 0;
    SpiMock() {
        connect(this, &QTcpServer::newConnection, this, [this]() {
            auto *socket = nextPendingConnection(); ++connections;
            socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
            connect(socket, &QTcpSocket::readyRead, socket, [this, socket]() {
                QByteArray pending = socket->property("pending").toByteArray() + socket->readAll();
                while (pending.size() >= 11) {
                    bool valid = false; const auto word = pending.mid(3, 8).toUInt(&valid, 16);
                    const int op = (word >> 26) & 63, ch = (word >> 16) & 1023;
                    if (!valid || !pending.startsWith("spi") || (op != 0 && op != 1 && op != 3) || ch > 255) illegalCommand = true;
                    pending.remove(0, 11); ++commands;
                    QByteArray reply(replyBytes, '\0'); auto *p = reinterpret_cast<uchar *>(reply.data());
                    qToLittleEndian<quint32>(3, p); qToLittleEndian<quint32>(pendingWord, p + 8);
                    pendingWord = 0;
                    const int echoedCh = mismatch ? (ch + 1) % 256 : ch;
                    if (op == 1) pendingWord = (1u << 26) | (quint32(echoedCh) << 16) |
                        (quint32(changingRec && dacReads >= 256 && ch == 17 ? 0x840 : 0x860) << 4) | 5;
                    if (op == 3) { pendingWord = (3u << 26) | (quint32(echoedCh) << 16) | 0x8000u | (dacReads >= 256 ? 1u : 0u); ++dacReads; }
                    if (truncated) socket->write(reply.left(8));
                    else {
                        socket->write(reply.left(5));
                        QTimer::singleShot(0, socket, [socket, reply]() { socket->write(reply.mid(5)); });
                    }
                }
                socket->setProperty("pending", pending);
            });
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        });
        listen(QHostAddress::LocalHost, 0);
    }
};

class AddressMock : public QTcpServer {
public:
    QVector<quint16> rec = QVector<quint16>(256, 0x840);
    int alias = 0, writes = 0, connections = 0, replyBytes = 12;
    bool ignoreWrites = false, invalidCommand = false, disconnectOnce = false;
    std::function<void()> onWrite;
    AddressMock() {
        connect(this, &QTcpServer::newConnection, this, [this]() {
            auto *socket = nextPendingConnection(); ++connections;
            socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
            connect(socket, &QTcpSocket::readyRead, socket, [this, socket]() {
                QByteArray pending = socket->property("pending").toByteArray() + socket->readAll();
                while (pending.size() >= 11) {
                    const quint32 word = pending.mid(3, 8).toUInt(nullptr, 16); pending.remove(0, 11);
                    const int op = (word >> 26) & 63, ch = (word >> 16) & 1023;
                    if (ch > 255 || (op != 0 && op != 1 && op != 4)) { invalidCommand = true; socket->abort(); return; }
                    const int address = alias == 2 ? ch & ~3 : alias == 3 ? ch % 128 : ch;
                    QByteArray reply(replyBytes, '\0'); auto *p = reinterpret_cast<uchar *>(reply.data());
                    qToLittleEndian<quint32>(3, p);
                    qToLittleEndian<quint32>(socket->property("pipeline").toUInt(), p + 8);
                    socket->setProperty("pipeline", op == 1 ? (1u << 26) | (quint32(ch) << 16) | (quint32(rec[address]) << 4) | 15u : 0u);
                    if (op == 4) {
                        ++writes;
                        if (!ignoreWrites) {
                            if (alias == 1) for (int i = ch & ~3; i < (ch & ~3) + 4; ++i) rec[i] = word & 0xfff;
                            else rec[address] = word & 0xfff;
                        }
                        if (onWrite) onWrite();
                        if (disconnectOnce) { disconnectOnce = false; socket->abort(); return; }
                    }
                    socket->write(reply.left(5));
                    QTimer::singleShot(0, socket, [socket, reply]() { socket->write(reply.mid(5)); });
                }
                socket->setProperty("pending", pending);
            });
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        });
        listen(QHostAddress::LocalHost, 0);
    }
    QVector<RegisterReadback> snapshot() const {
        QVector<RegisterReadback> rows(256);
        for (int ch = 0; ch < 256; ++ch) {
            auto &r = rows[ch]; r.valid = true; r.rec = rec[ch]; r.dHp = 15; r.dac = 0x8001;
            r.recReply = QByteArray(replyBytes, '\0');
            qToLittleEndian<quint32>(3, r.recReply.data());
            qToLittleEndian<quint32>((1u << 26) | (quint32(ch) << 16) | (quint32(r.rec) << 4) | 15u, r.recReply.data() + 8);
        }
        return rows;
    }
};

static bool independentCase(const QString &kind) {
    QSet<int> unique;
    for (int ch = 0; ch < 256; ++ch) {
        const quint16 original = 0x840 | ((ch & 7) << 2);
        const quint16 target = independentRecValue(original, ch);
        if (!check((target & ~0x7e3) == (original & ~0x7e3), "protected REC bits preserved")) return false;
        unique.insert(target);
    }
    if (!check(unique.size() == 256 && independentRecValue(0x840, 0) == 0x800 && independentRecValue(0x840, 4) == 0x801 &&
               independentRecValue(0x840, 255) == 0xfe3, "all block/local combinations unique")) return false;
    AddressMock server;
    if (kind == "independent_4100") server.replyBytes = 4100;
    if (kind == "broadcast") server.alias = 1;
    if (kind == "local_alias") server.alias = 2;
    if (kind == "block_alias") server.alias = 3;
    if (kind.startsWith("independent")) for (int ch = 0; ch < 256; ++ch) server.rec[ch] |= (ch & 7) << 2;
    const auto originals = server.snapshot();
    const auto originalValues = server.rec;
    QTemporaryDir directory;
    const auto path = directory.filePath(QStringLiteral("pending.json"));
    RegisterVerificationWorker worker(QStringLiteral("127.0.0.1"), server.serverPort(), server.replyBytes, originals, path, QStringLiteral("test"));
    worker.commandSpacingMs = 0; worker.timeoutMs = 250;
    if (kind == "cancel_restore") server.onWrite = [&]() { if (server.writes == 12) worker.cancel(); };
    if (kind == "disconnect_restore") server.disconnectOnce = true;
    if (kind == "restore_failure") QObject::connect(&worker, &RegisterVerificationWorker::stageProgress, &server,
        [&](const QString &, int, int, int, bool restoring) { if (restoring) server.ignoreWrites = true; });
    worker.start();
    if (!spinUntil([&]() { return worker.isFinished(); }, 45000)) { worker.cancel(); worker.wait(); return check(false, "verification timeout"); }
    worker.wait();
    if (!check(!server.invalidCommand, "no DAC/CT/global reset commands sent")) return false;
    if (kind == "restore_failure") {
        if (!check(worker.verified && !worker.restorationConfirmed && worker.needsRecovery, "failed restore cannot pass")) return false;
        QJsonObject metadata; QVector<RegisterReadback> saved; QString why;
        if (!check(loadRegisterRecovery(path, &metadata, &saved, &why) && metadata.value("restore_required").toBool(), "persistent recovery snapshot")) return false;
        const int writesBefore = server.writes;
        RegisterVerificationWorker blocked(QStringLiteral("127.0.0.1"), server.serverPort(), 12, originals, path, QStringLiteral("test"));
        blocked.commandSpacingMs = 0; blocked.start(); blocked.wait();
        if (!check(blocked.needsRecovery && server.writes == writesBefore, "pending recovery cannot be overwritten")) return false;
        server.ignoreWrites = false;
        RegisterVerificationWorker recovery(QStringLiteral("127.0.0.1"), server.serverPort(), 12, saved, path, QStringLiteral("test"), true);
        recovery.commandSpacingMs = 0; recovery.start();
        const bool done = spinUntil([&]() { return recovery.isFinished(); }, 30000); recovery.wait();
        return check(done && recovery.restorationConfirmed && !recovery.needsRecovery && server.rec == originalValues, "explicit retry restores original snapshot");
    }
    const bool expectPass = kind.startsWith("independent");
    if (!check(worker.verified == expectPass, "address errors/cancellation not reported as pass") ||
        !check(worker.restorationConfirmed && !worker.needsRecovery && server.rec == originalValues, "all originals restored after test/cancel/disconnect")) return false;
    QJsonObject metadata; QString why;
    if (!check(loadRegisterRecovery(path, &metadata, nullptr, &why) && !metadata.value("restore_required").toBool(), "confirmed recovery committed")) return false;
    return true;
}

static bool protocolCase() {
    for (int length : {12, 4100}) {
        SpiMock server; server.replyBytes = length; server.changingRec = true;
        RegisterScanWorker scan(QStringLiteral("127.0.0.1"), server.serverPort(), length, 2);
        scan.commandSpacingMs = 0; scan.start();
        if (!spinUntil([&]() { return scan.isFinished(); }, 45000)) { scan.cancel(); scan.wait(); return check(false, "SPI mock scan timeout"); }
        scan.wait();
        if (!check(scan.complete, qPrintable(scan.error)) || !check(server.commands == 3072, "exactly read/dummy commands only") ||
            !check(!server.illegalCommand && server.connections == 1, "single persistent readonly connection") ||
            !check(scan.rows[255].valid && scan.rows[255].stable, "CB_OK toggle must not break stability") ||
            !check(!scan.rows[17].stable, "REC change must be detected") ||
            !check(scan.rows[255].dac == 0x8001 && scan.rows[255].dHp == 5, "correct bit fields and word2") ||
            !check(scan.rows[255].recReply.size() == length, "complete raw evidence retained")) return false;
    }
    for (bool truncate : {false, true}) {
        SpiMock server; server.truncated = truncate; server.mismatch = !truncate;
        RegisterScanWorker scan(QStringLiteral("127.0.0.1"), server.serverPort(), 4100, 1);
        scan.commandSpacingMs = 0; scan.timeoutMs = 150; scan.start();
        const bool finished = spinUntil([&]() { return scan.isFinished(); }, 2000); scan.cancel(); scan.wait();
        if (!check(finished && !scan.complete && !scan.error.isEmpty(), "truncated/wrong-address reply must fail")) return false;
    }
    SpiMock server; server.truncated = true;
    RegisterScanWorker scan(QStringLiteral("127.0.0.1"), server.serverPort(), 4100, 2);
    scan.start(); QTimer::singleShot(60, [&scan]() { scan.cancel(); });
    bool finished = spinUntil([&]() { return scan.isFinished(); }, 700); scan.cancel(); scan.wait();
    if (!check(finished && !scan.complete, "cancel bounded during incomplete reply")) return false;
    QTcpServer portProbe; portProbe.listen(QHostAddress::LocalHost, 0);
    const int port = portProbe.serverPort(); portProbe.close();
    DummyStreamServer dummy; if (!dummy.start(port, port)) return false;
    RegisterScanWorker native(QStringLiteral("127.0.0.1"), port, 12, 2);
    native.commandSpacingMs = 0; native.start();
    const bool nativeFinished = spinUntil([&]() { return native.isFinished(); }, 30000);
    if (!nativeFinished) native.cancel(); native.wait();
    return check(nativeFinished && native.complete && native.rows[255].stable && native.rows[255].rec == 0x860,
                 "built-in dummy actual SPI readback path");
}

static bool psdCase() {
    constexpr int n = 1024; constexpr double fs = 8192;
    std::mt19937 rng(17); std::normal_distribution<double> noise(0, 0.002);
    QVector<double> x(n), w(n); double mean = 0, w2 = 0;
    for (int i = 0; i < n; ++i) { x[i] = 1.3 + noise(rng) + 0.01 * std::sin(2 * pi * 127 * i / n); mean += x[i]; }
    mean /= n;
    for (int i = 0; i < n; ++i) { w[i] = 0.5 - 0.5 * std::cos(2 * pi * i / (n - 1)); w2 += w[i] * w[i]; }
    const auto psd = noisePowerSpectrum(x, fs);
    if (!check(psd.size() == n / 2 + 1, "PSD includes Nyquist")) return false;
    double integrated = 0, weighted = 0;
    for (int i = 0; i < n; ++i) weighted += std::pow((x[i] - mean) * w[i], 2) / w2;
    for (double v : psd) integrated += v * fs / n;
    if (!check(std::abs(integrated - weighted) < 1e-15, "Hann Parseval energy normalization")) return false;
    for (int k : {0, 1, 17, 126, 127, 128, 511, 512}) {
        std::complex<double> sum{};
        for (int i = 0; i < n; ++i) sum += (x[i] - mean) * w[i] * std::exp(std::complex<double>(0, -2 * pi * k * i / n));
        const double expected = std::norm(sum) / (fs * w2) * ((k == 0 || k == n / 2) ? 1 : 2);
        if (!check(std::abs(psd[k] - expected) < 1e-16, "FFT agrees with independent direct DFT")) return false;
    }
    return check(noisePowerSpectrum(QVector<double>(300, 1), fs).isEmpty(), "reject non-power-of-two FFT cost");
}

static QVector<RegisterReadback> goodRegisters() {
    QVector<RegisterReadback> registers(256);
    for (auto &r : registers) { r.rec = 0x860; r.dac = 0x8000; r.valid = true; r.stable = true; }
    return registers;
}

static NoiseDiagnosticAccumulator makeNoise(bool tdm, bool badTimestamp = false, bool noiseBackground = false) {
    NoiseDiagnosticOptions o; o.frameRate = tdm ? 32768 : 8192; o.seconds = 1; o.fftSize = 1024;
    o.bandLow = 200; o.bandHigh = 2000; o.tdm = tdm; o.checkTimestamp = true; o.noExcitationConfirmed = true;
    NoiseDiagnosticAccumulator accumulator(o);
    std::mt19937 random(20261028); std::normal_distribution<double> gaussian(0, 1);
    QByteArray frame(1024, '\0'); auto *p = reinterpret_cast<uchar *>(frame.data());
    for (int i = 0; i < int(o.frameRate); ++i) {
        const int phase = i % 4, sample = tdm ? i / 4 : i;
        for (int ch = 0; ch < 256; ++ch) {
            int code = qRound(1800 + (tdm ? phase * 120 : 0) + (40 + (tdm ? phase * 20 : 0)) * std::sin(2 * pi * 1000 * sample / o.laneRate()));
            if (noiseBackground) code = qRound(2000 + phase * 40 + (1.0 + (ch % 16) * 0.15 + phase * 0.12) * gaussian(random));
            if (ch == 0) code = 0;
            const quint32 ts = ((0xffff0u + i) & 0xfffff) + (badTimestamp && i == 500 && ch == 10 ? 1 : 0);
            qToLittleEndian<quint32>((ts << 12) | code, p + ch * 4);
        }
        accumulator.addFrame(frame.constData(), i);
    }
    accumulator.finalize(goodRegisters()); return accumulator;
}

static bool noiseCase() {
    for (bool tdm : {false, true}) {
        auto result = makeNoise(tdm);
        if (!check(result.finished() && result.rows.size() == (tdm ? 1024 : 256), "all ADCs / all four TDM phases")) return false;
        if (!check(result.gaps == 0 && result.timestampErrors == 0, "timestamp wrap continuous")) return false;
        if (!check(result.rows[0].severity == 3, "constant zero is invalid, not low noise success")) return false;
        for (int phase = 0; phase < (tdm ? 4 : 1); ++phase) {
            const auto &r = result.rows[tdm ? 4 + phase : 1];
            const double expected = (40 + phase * 20) * 1.8 / 4096 / std::sqrt(2.0);
            if (!check(std::abs(r.bandRms / expected - 1) < 0.015, "TDM phase amplitude and Fs/4 band integration") ||
                !check(std::abs(r.mean - (1800 + phase * 120) * 1.8 / 4096) < 0.0001, "TDM phase DC mapping") ||
                !check(std::abs(r.inputRms * 60 - r.bandRms) < 1e-12, "input gain division") ||
                !check(r.windows == 8 && r.preview.size() == 1024 && r.probeVolts.size() == int(result.options.laneRate()), "bounded windows, preview and continuous probe data") ||
                !check(r.issues.contains(QStringLiteral("窄带峰/疑似外部信号")), "sine not mistaken for qualified noise")) return false;
        }
    }
    auto bad = makeNoise(false, true);
    if (!check(bad.timestampErrors == 1 && bad.rows[1].severity == 3, "intra-frame timestamp mismatch invalidates capture")) return false;
    NoiseDiagnosticOptions o; o.tdm = true;
    if (!check(!o.validationError().isEmpty(), "reject band beyond TDM Nyquist")) return false;
    o.bandHigh = 2000;
    NoiseDiagnosticAccumulator dropped(o);
    QByteArray frame(1024, '\0'); dropped.addFrame(frame.constData(), 0); dropped.addFrame(frame.constData(), 2);
    if (!check(dropped.gaps == 1, "source-coordinate gaps tracked")) return false;
    NoiseDiagnosticOptions tailOptions; tailOptions.frameRate = 4000; tailOptions.seconds = 2; tailOptions.fftSize = 1024; tailOptions.bandHigh = 1500;
    NoiseDiagnosticAccumulator tail(tailOptions);
    for (int f = 0; f < 8000; ++f) {
        for (int ch = 0; ch < 256; ++ch) qToLittleEndian<quint32>(f < 4000 ? 1000 : 1500, frame.data() + ch * 4);
        tail.addFrame(frame.constData(), f);
    }
    tail.finalize(goodRegisters());
    return check(tail.rows[5].probeFirstSample == 4000 && tail.rows[5].probeVolts.size() == 4000 &&
        std::abs(tail.rows[5].probeVolts.first() - 1500 * (1.8 / 4096)) < 1e-6,
        "probe retains the latest continuous window, not the startup transient");
}

static bool evidenceCase(const QString &path) {
    QFile metadata(QDir(path).filePath(QStringLiteral("result.json")));
    if (!metadata.open(QIODevice::ReadOnly)) return check(false, "read evidence manifest");
    const auto rows = QJsonDocument::fromJson(metadata.readAll()).array();
    int verified = 0;
    for (const auto &value : rows) {
        const auto entry = value.toObject();
        if (entry.value(QStringLiteral("phase")).toString() != QStringLiteral("dummy_after")) continue;
        const int ch = entry.value(QStringLiteral("channel")).toInt();
        const QString name = QStringLiteral("r%1_ch%2_dummy_after.bin").arg(entry.value(QStringLiteral("repeat")).toInt()).arg(ch);
        QFile file(QDir(path).filePath(name)); if (!file.open(QIODevice::ReadOnly)) return false;
        const auto bytes = file.readAll(); quint16 rec = 0; quint8 dhp = 0; QString error;
        if (!check(decodeRegisterReply(bytes, 1, ch, &rec, &dhp, &error), qPrintable(error)) ||
            !check(rec == entry.value(QStringLiteral("rec")).toString().toUShort(nullptr, 16), "actual board REC agrees with archived independent decode")) return false;
        std::cout << name.toStdString() << " REC=" << rec << " D_HP=" << int(dhp) << " sha256="
                  << QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex().constData() << '\n';
        ++verified;
    }
    return check(verified == 4, "four archived real-board packets verified without hardware access");
}

static bool lifecycleCase() {
    NoiseDiagnosticOptions o;
    auto queue = std::make_shared<ThreadSafeQueue<QByteArray>>(2);
    NoiseDiagnosticWorker waiting(o, goodRegisters(), queue, 1);
    waiting.start(); QTimer::singleShot(60, [&]() { waiting.cancel(); });
    const bool stopped = spinUntil([&]() { return waiting.isFinished(); }, 700); waiting.cancel(); waiting.wait();
    if (!check(stopped && !waiting.complete, "cancel waiting-for-first-frame worker")) return false;
    StreamBlockInfo stale; stale.epoch = 4; stale.frameIndices = {0};
    queue->push(QByteArray(1024, '\0'), false, nullptr, stale);
    NoiseDiagnosticWorker changed(o, goodRegisters(), queue, 5);
    changed.start(); const bool ended = spinUntil([&]() { return changed.isFinished(); }, 700); changed.cancel(); changed.wait();
    return check(ended && !changed.complete && changed.error.contains(QStringLiteral("epoch")), "reject stale epoch");
}

static QVector<float> probeBackground(double fs, double gain, double noiseUv, double dc = 0.9) {
    std::mt19937 random(81273); std::normal_distribution<double> noise(0, noiseUv * gain * 1e-6);
    QVector<float> data(static_cast<int>(fs));
    for (auto &v : data) v = float(qBound(0, qRound((dc + noise(random)) / (1.8 / 4096)), 4095) * (1.8 / 4096));
    return data;
}

static bool spikeProbeCase(const QString &kind) {
    SpikeProbeConfig cfg;
    auto data = probeBackground(cfg.sampleRate, cfg.gain, 5);
    const auto untouched = data;
    auto result = evaluateSpikeProbe(data, cfg);
    std::cout << "probe ok=" << result.ok << " injected=" << result.injectedPeaks.size()
              << " matched=" << result.matched << " extra=" << result.extra << " overlap=" << result.overlaps
              << " clipped=" << result.clipped << " rms=" << result.backgroundRmsUv
              << " peak/noise=" << result.peakToNoise << " error=" << result.error.toStdString() << '\n';
    if (!check(result.ok && result.injectedPeaks.size() >= 3 && result.matched == result.injectedPeaks.size() &&
               result.extra <= 1 && result.clipped == 0 && result.overlaps == 0, "clear spike detected in measured background")) return false;
    if (!check(data == untouched && result.originalV.size() == data.size(), "injection never modifies raw input")) return false;
    if (!check(result.injectionStarts.size() == result.injectedPeaks.size() && result.injectedInputUv.size() == data.size() &&
        std::abs(*std::min_element(result.injectedInputUv.begin(), result.injectedInputUv.end()) + cfg.amplitudeUv) < 1e-8,
        "unfiltered synthetic template and injection starts preserved")) return false;
    if (!check(spikeProbeJson(result).value("template_model") == "synthetic_two_gaussian_biphasic_not_measured_neuron",
        "report identifies synthetic rather than measured template")) return false;
    for (int i = 0; i < data.size(); ++i) if (!check(result.originalV[i] == data[i], "original trace preserved exactly")) return false;
    if (kind == "probe_gain") {
        double peak = 0; for (int i = 0; i < data.size(); ++i) peak = qMax(peak, result.originalV[i] - result.mixedV[i]);
        if (!check(std::abs(peak - cfg.amplitudeUv * 1e-6 * cfg.gain) < 1.8 / 4096, "input amplitude scaled by front-end gain before ADC quantization")) return false;
        cfg.gain = 180; auto highGain = evaluateSpikeProbe(probeBackground(cfg.sampleRate, cfg.gain, 5), cfg);
        if (!check(highGain.ok && highGain.matched == highGain.injectedPeaks.size() &&
            std::abs(highGain.backgroundRmsUv / result.backgroundRmsUv - 1) < 0.25, "input-referred noise consistent at 60x/180x")) return false;
        cfg.sampleRate = 5000; auto tdm = evaluateSpikeProbe(probeBackground(cfg.sampleRate, cfg.gain, 5), cfg);
        if (!check(tdm.ok && tdm.lowpassHz == 2250 && tdm.matched >= 0.9 * tdm.injectedPeaks.size(), "probe uses TDM per-lane Fs and Nyquist-safe filter")) return false;
    } else if (kind == "probe_limits") {
        cfg.amplitudeUv = 5000; cfg.gain = 180;
        auto clipped = evaluateSpikeProbe(probeBackground(cfg.sampleRate, cfg.gain, 2, 0.2), cfg);
        if (!check(clipped.ok && clipped.clipped > 0, "ADC clipping is reported")) return false;
        for (double v : clipped.mixedV) if (!check(v >= 0 && v <= 4095 * (1.8 / 4096), "mixed ADC remains in range")) return false;
        if (!check(!evaluateSpikeProbe(data.mid(0, 100), cfg).ok, "short record rejected")) return false;
        cfg.gain = 0; if (!check(!evaluateSpikeProbe(data, cfg).ok, "invalid gain rejected")) return false;
        cfg.gain = 60; data[10] = std::numeric_limits<float>::quiet_NaN();
        if (!check(!evaluateSpikeProbe(data, cfg).ok, "nonfinite source rejected")) return false;
        NoiseDiagnosticOptions options; options.frameRate = 200000; options.tdm = true;
        NoiseDiagnosticAccumulator bounded(options);
        qint64 reserved = 0; for (const auto &row : bounded.rows) reserved += row.probeVolts.capacity() * qint64(sizeof(float));
        if (!check(reserved <= 65 * 1024 * 1024, "all-lane probe storage bounded near 64 MiB")) return false;
    } else if (kind == "probe_detection") {
        auto noisy = evaluateSpikeProbe(probeBackground(cfg.sampleRate, cfg.gain, 400), cfg);
        if (!check(noisy.ok && noisy.missed > result.missed && noisy.matched < 0.5 * noisy.injectedPeaks.size(), "submerged spikes do not falsely pass")) return false;
        cfg.amplitudeUv = 500;
        auto existing = evaluateSpikeProbe(data, cfg);
        QVector<float> withSpikes; for (double v : existing.mixedV) withSpikes << float(v);
        cfg.amplitudeUv = 150;
        auto overlapping = evaluateSpikeProbe(withSpikes, cfg);
        if (!check(overlapping.ok && overlapping.overlaps > 0, "existing background events cannot be credited as unambiguous injected hits")) return false;
        cfg.enabled = false; auto disabled = evaluateSpikeProbe(data, cfg);
        if (!check(disabled.injectionStarts.isEmpty() &&
            std::all_of(disabled.injectedInputUv.begin(), disabled.injectedInputUv.end(), [](double v) { return v == 0; }), "disabled injection has no colored event windows or template")) return false;
        if (!check(disabled.ok && disabled.injectedPeaks.isEmpty() && disabled.mixedV == disabled.originalV, "disabled injection preserves the displayed source")) return false;
    }
    const auto json = spikeProbeJson(result);
    return check(json.value("software_only").toBool() && !json.value("hardware_stimulation").toBool() &&
        result.alignedUv.size() <= result.detectedSamples.size(), "report and snippets reflect software experiment and actual detector candidates");
}

namespace ccv2 {
class ChipDiagnosticsTestAccess {
public:
    static bool verificationUi(bool closeDuringWrite, bool readOnly = false) {
        QTemporaryDir dir;
        ConfigManager config(dir.filePath(QStringLiteral("config.ini")));
        SessionHub hub;
        AddressMock server;
        DummyStreamServer dummy;
        QTcpServer portProbe; portProbe.listen(QHostAddress::LocalHost, 0);
        const int dummyPort = portProbe.serverPort(); portProbe.close();
        if (!closeDuringWrite && !dummy.start(dummyPort, dummyPort)) return false;
        const int port = closeDuringWrite ? server.serverPort() : dummyPort;
        NetworkState network(QStringLiteral("127.0.0.1"), port, port);
        ChipDiagnosticsPanel panel(&config, &network, &hub);
        panel.m_protocolDelayMs = 0;
        panel.m_profile->setCurrentIndex(1);
        panel.m_duration->setValue(1); panel.m_fs->setValue(20000);
        bool deferred = false, closeReady = false;
        QObject::connect(&panel, &ChipDiagnosticsPanel::closeReady, &panel, [&]() { closeReady = true; });
        if (closeDuringWrite) {
            panel.m_registers = server.snapshot(); panel.m_scanComplete = true; panel.m_stale = false;
            server.onWrite = [&]() { if (server.writes == 12) deferred = !panel.requestClose(); };
            panel.startVerification();
        } else {
            if (readOnly) panel.startPreflight();
            else {
                panel.m_fs->setValue(2000); // Invalid noise settings must not gate SPI.
                panel.m_fft->setCurrentIndex(2);
                panel.startScan(true);
            }
        }
        const bool done = spinUntil([&]() { return !panel.isBusy(); }, 45000);
        if (!done) panel.shutdown();
        if (!check(done && !panel.m_recoveryBlocked, "UI verification/restoration completion")) return false;
        if (closeDuringWrite) {
            if (!check(deferred && closeReady && panel.m_verification.value("restoration_confirmed").toBool() &&
                !panel.m_verification.value("rec_verified").toBool(), "close deferred until cancelled write restored")) return false;
            for (int ch = 0; ch < 256; ++ch) if (!check(server.rec[ch] == 0x840, "close restored every channel")) return false;
        } else if (readOnly) {
            std::cout << "readonly noise=" << panel.m_noiseComplete << " verification_empty=" << panel.m_verification.isEmpty()
                      << " frames=" << panel.m_frames << " error=" << panel.m_resultError.toStdString() << '\n';
            if (!check(panel.m_noiseComplete && panel.m_verification.isEmpty() && panel.m_registers.isEmpty() && !panel.m_scanComplete,
                "noise capture has no SPI prerequisite")) return false;
            const auto time = panel.m_noiseTime;
            const auto original = panel.m_noise[0].probeVolts;
            const double inputNoise = panel.m_noise[0].inputRms;
            panel.m_gain->setValue(180);
            if (!check(std::abs(panel.m_noise[0].inputRms * 3 - inputNoise) < 1e-12 && panel.m_noiseTime == time,
                "gain rescaling needs neither SPI nor recapture")) return false;
            panel.m_passes->setCurrentIndex(1);
            panel.startScan(false);
            if (!check(panel.m_probeAmplitude->isEnabled(), "software probe remains usable during SPI check")) return false;
            panel.m_probeAmplitude->setValue(260);
            if (!check(spinUntil([&]() { return !panel.isBusy(); }, 30000), "standalone SPI refresh completes")) return false;
            if (!check(panel.m_noiseTime == time && panel.m_noise[0].probeVolts == original && panel.m_noise[0].gain == 180 && !hub.isRunning(),
                "SPI refresh preserves noise data and user gain without restarting acquisition")) return false;
        } else if (!check(panel.m_verification.value("rec_verified").toBool() &&
                          panel.m_verification.value("restoration_confirmed").toBool() && !panel.m_noiseComplete && panel.m_frames == 0 && !hub.isRunning(),
                          "SPI check ends after restoration without starting data capture")) return false;
        panel.shutdown(); return true;
    }
    static bool gui(const QString &output) {
        QTemporaryDir dir; ConfigManager config(dir.filePath(QStringLiteral("test.ini")));
        NetworkState network(QStringLiteral("127.0.0.1"), 10086, 10086); SessionHub hub;
        QMainWindow window;
        ChipDiagnosticsPanel panel(&config, &network, &hub);
        window.setCentralWidget(&panel);
        ThemeManager theme; theme.apply(QStringLiteral("dark")); panel.setTheme(theme.currentPalette());
        panel.selectLane(8); panel.m_tdm->setChecked(true);
        if (!check(panel.m_selectedLane == 32, "ADC selection remains the same physical ADC when enabling TDM")) return false;
        panel.selectLane(35); panel.m_tdm->setChecked(false);
        if (!check(panel.m_selectedLane == 8, "disabling TDM keeps ADC identity")) return false;
        panel.m_registers = goodRegisters(); panel.m_scanComplete = true; panel.m_scanPasses = 2;
        panel.m_stale = false; panel.m_scanTime = QStringLiteral("2026-10-15T12:00:00Z"); panel.m_endpoint = endpointFor(network);
        auto result = makeNoise(true, false, true);
        panel.m_tdm->setChecked(true); panel.m_fs->setValue(result.options.frameRate);
        panel.m_duration->setValue(result.options.seconds); panel.m_fft->setCurrentIndex(0);
        panel.m_low->setValue(result.options.bandLow); panel.m_high->setValue(result.options.bandHigh);
        panel.m_quiet->setChecked(true); panel.m_timestamp->setChecked(true);
        panel.m_simulated = true; panel.m_noiseSimulated = true; panel.m_noiseTime = panel.m_scanTime;
        panel.m_noiseEndpoint = endpointFor(network);
        panel.m_status->setText(QStringLiteral("模拟背景样例 · 非实板结果"));
        panel.m_noiseOptions = result.options; panel.m_noiseOptions.calibratedGain = panel.m_gain->value();
        panel.m_noise = result.rows; panel.m_frames = result.frames; panel.m_noiseComplete = true;
        panel.rebuildResults(); panel.selectLane(7); window.resize(1320, 820); window.show(); QCoreApplication::processEvents();
        if (!check(spinUntil([&]() { return panel.m_probeResult.ok && panel.m_probeResultLane == 7; }, 5000), "initial probe computed")) return false;
        if (!output.isEmpty()) window.grab().save(output);
        panel.m_mapMode->setCurrentIndex(1); QCoreApplication::processEvents();
        if (!output.isEmpty()) window.grab().save(output + QStringLiteral(".heatmap.png"));
        const QSize before = window.size(); panel.rebuildResults(); QCoreApplication::processEvents();
        if (!check(window.size() == before, "dynamic results must not resize window")) return false;
        if (!check(panel.findChildren<QTableWidget *>().isEmpty(), "overview has no per-channel register table") ||
            !check(panel.m_laneSelect->maximum() == 1023, "overview can inspect every TDM phase") ||
            !check(panel.report().value(QStringLiteral("noise")).toArray().size() == 1024, "JSON contains all results")) return false;
        panel.exportReportTo(dir.filePath(QStringLiteral("diagnostic.json")));
        if (!check(spinUntil([&]() { return !panel.m_exportWatcher.isRunning(); }, 5000), "background JSON export finishes")) return false;
        QFile exported(dir.filePath(QStringLiteral("diagnostic.json")));
        if (!check(exported.open(QIODevice::ReadOnly) && QJsonDocument::fromJson(exported.readAll()).object()
            .value(QStringLiteral("noise")).toArray().size() == 1024, "atomic exported report contains all 1024 lanes")) return false;
        auto *tabs = panel.findChild<QTabWidget *>(); tabs->setCurrentIndex(1);
        panel.selectLane(7); QCoreApplication::processEvents();
        if (!check(spinUntil([&]() { return panel.m_probeResult.ok && panel.m_probeResultLane == 7; }, 5000), "software spike probe completes off UI thread")) return false;
        const auto beforeProbe = panel.m_noise[7].probeVolts;
        panel.m_probeAmplitude->setValue(300); panel.selectLane(8); panel.m_probeAmplitude->setValue(150);
        if (!check(spinUntil([&]() { return panel.m_probeResult.ok && panel.m_probeResultLane == 8 && panel.m_probeResult.config.amplitudeUv == 150; }, 5000),
            "latest lane/parameters win over stale background tasks") || !check(panel.m_noise[7].probeVolts == beforeProbe, "GUI probe leaves measured data immutable")) return false;
        if (!output.isEmpty()) window.grab().save(output + QStringLiteral(".detail.png"));
        window.resize(920, 760); QCoreApplication::processEvents();
        if (!output.isEmpty()) window.grab().save(output + QStringLiteral(".compact.png"));
        if (!check(window.width() == 920, "control minimum sizes fit compact viewport")) return false;
        const auto geometryBefore = window.geometry();
        panel.m_optionsToggle->setChecked(true); QCoreApplication::processEvents();
        if (!check(window.geometry() == geometryBefore && panel.m_optionsDialog->isVisible(), "parameter window does not resize waveform page")) return false;
        if (!output.isEmpty()) panel.m_optionsDialog->grab().save(output + QStringLiteral(".parameters.png"));
        panel.m_optionsDialog->close(); QCoreApplication::processEvents();
        if (!check(!panel.m_optionsToggle->isChecked(), "parameter button follows dialog closure")) return false;
        theme.apply(QStringLiteral("light")); panel.setTheme(theme.currentPalette());
        if (!check(spinUntil([&]() { return panel.m_probeResult.ok; }, 5000), "probe survives theme change")) return false;
        if (!output.isEmpty()) window.grab().save(output + QStringLiteral(".light.png"));
        panel.invalidateSnapshot(QStringLiteral("test write"));
        if (!check(panel.registerStatus(1).contains(QStringLiteral("历史")), "stale config marked explicitly")) return false;
        panel.setStartGuard([]() { return QStringLiteral("SPI busy"); }); panel.startScan(false);
        if (!check(!panel.isBusy(), "SPI exclusivity gate")) return false;
        panel.setStartGuard({});
        panel.m_profile->setCurrentIndex(1); panel.startScan(false);
        panel.shutdown();
        return check(!panel.m_scanWorker && !panel.m_noiseWorker, "shutdown joins workers");
    }
    static bool spikeSelection(const QString &output) {
        QTemporaryDir tmp;ConfigManager config(tmp.filePath("pick.ini"));SessionHub hub;ObservationGroup group;
        SpikePanel panel(&config);panel.setSessionHub(&hub);panel.setSharedObservationGroup(&group);
        ThemeManager theme;theme.apply("dark");
        panel.resize(1050,680);panel.show();QApplication::processEvents();
        auto *grid=panel.m_grid;auto *scope=panel.m_observationSource;
        auto visible=[&](int count){
            if(grid->m_visibleLanes.size()!=count || panel.m_displayCount!=count)return false;
            for(int i=0;i<count;++i){
                int lane=grid->m_visibleLanes[i];auto r=grid->cellRect(lane);
                if(r.w<=2 || r.h<=2 || grid->laneAt({r.x+r.w/2,r.y+r.h/2})!=lane)return false;
            }
            return true;
        };
        group.add({{7,-1}});
        if(!check(visible(256) && grid->m_rows==16 && grid->m_effColumns==16 && !panel.m_slotPages->isVisible(),
                  "direct grid is one labeled 16 by 16 page even with shared pins"))return false;
        bool opened=false;
        QTimer::singleShot(0,&panel,[&]{
            if(auto *dlg=qobject_cast<QDialog*>(QApplication::activeModalWidget())){opened=true;dlg->reject();}
        });
        scope->setCurrentIndex(1);scope->activated(1);
        if(!check(opened && scope->currentIndex()==0 && visible(256),"empty custom scope opens picker; cancel restores all"))return false;
        QVector<float> retained(panel.m_store.snippetLength(),50e-6f);
        panel.m_store.addSnippet(7,retained.constData());
        auto *picker=panel.findChild<QPushButton*>("spikePickChannels");
        if(!check(picker!=nullptr,"page has a channel picker"))return false;
        auto pick=[&](const QString &range,int extra,bool apply){
            bool good=false;
            QTimer::singleShot(0,&panel,[&]{
                auto *dlg=qobject_cast<QDialog*>(QApplication::activeModalWidget());
                if(!dlg)return;
                auto *edit=dlg->findChild<QLineEdit*>("spikeChannelNumbers");
                auto *cells=dlg->findChild<QTableWidget*>("spikeChannelChoices");
                auto *ok=dlg->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
                edit->setText("1024");edit->textEdited(edit->text());good=!ok->isEnabled();
                edit->setText(range);edit->textEdited(range);good &= ok->isEnabled();
                if(extra>=0){
                    int row=extra/16,col=extra%16;
                    if(panel.m_tdmEnabled){
                        auto *pages=dlg->findChild<QTabBar*>("spikePickerPages");
                        const int adc=extra/4,slot=panel.observationToRelativeId(extra)%4;
                        pages->setCurrentIndex(adc/64);
                        row=(adc%64/8)*3+1+slot/2;col=(adc%8)*2+slot%2;
                    }
                    auto clickItem=[&](QTableWidgetItem *item){
                    cells->scrollToItem(item);QPointF pt=cells->visualItemRect(item).center();
                    QMouseEvent down(QEvent::MouseButtonPress,pt,pt,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
                    QMouseEvent up(QEvent::MouseButtonRelease,pt,pt,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
                    QApplication::sendEvent(cells->viewport(),&down);QApplication::sendEvent(cells->viewport(),&up);
                    };
                    if(extra==1023){
                        auto *header=cells->item(21,14);
                        clickItem(header);good &= edit->text().contains("1020-1023");
                        clickItem(header);good &= !edit->text().contains("1020");
                    }
                    auto *item=cells->item(row,col);clickItem(item);
                    good &= item->isSelected();
                }
                if(!output.isEmpty() && extra==1023)dlg->grab().save(output+".picker.png");
                if(apply)ok->click();else dlg->reject();
            });
            picker->click();return good;
        };
        if(!check(pick("0,7-8",255,true) && grid->m_visibleLanes==QVector<int>({0,7,8,255}),
                  "range entry and mouse selection both apply to the main grid"))return false;
        if(!check(panel.m_store.totalSpikes(7)==1 && grid->m_seen.value(7)==1,
                  "filtered grid redraws preexisting retention without clearing the store"))return false;
        scope->setCurrentIndex(0);
        hub.tdmContext()->setState(true,true);group.setChannels({{7,1}});
        hub.tdmContext()->setPair02(false);QApplication::processEvents();
        QSet<int> reached;
        for(int offset:{0,1,2,3}){
            panel.m_phaseOffset->setCurrentIndex(offset);
            reached.clear();
            for(int page=0;page<4;++page){
                panel.m_slotPages->setCurrentIndex(page);
                if(!check(visible(256) && panel.m_slotPages->isVisible() && grid->m_rows==16 && grid->m_effColumns==16,
                          "TDM is four fixed ADC pages"))return false;
                for(int i=0;i<64;++i)for(int slot=0;slot<4;++slot){
                    const int adc=page*64+i,id=4*adc+(slot+offset)%4;
                    const auto box=grid->groupBox(i);
                    const QPoint center(box.x()+box.width()*(1+2*(slot%2))/4,
                                        box.y()+box.height()*(slot<2?2:4)/5);
                    if(!check(grid->laneAt(center)==id && grid->m_labels[id]==adc &&
                              grid->laneAt(box.topLeft()+QPoint(4,3))==-1,
                              "four hit regions share one ADC heading with correct relative-slot order"))return false;
                    reached.insert(id);
                }
            }
            if(!check(reached.size()==1024 && !hub.tdmContext()->pair02(),"pages cover all lanes without changing global pair"))return false;
        }
        panel.focusRelativeChannel(29,true);
        if(!check(panel.m_slotPages->currentIndex()==0 && panel.m_selectedLane==28,"external relative-slot focus reveals correct ADC page"))return false;
        QVector<float> trace(panel.m_store.snippetLength(),50e-6f);
        for(int lane:{30,901,901})panel.m_store.addSnippet(lane,trace.constData());
        QVector<qint64> counts;panel.m_store.snapshotStats(&counts,nullptr,nullptr);
        panel.updateTriggerSummary(counts);panel.populateTriggerMenu();
        auto hits=panel.m_triggered->menu()->actions();
        if(!check(grid->m_triggerCounts.value(901)==2 && hits.size()==2 && hits[0]->data().toInt()==901 &&
                  hits[0]->text().contains("ADC 225 · R2") && hits[0]->text().contains("2 次") &&
                  panel.m_slotPages->tabText(3).contains("1 路"),"off-page triggers include source slot and count, not the offset lane number"))return false;
        QApplication::processEvents();
        QToolButton *shortcut=nullptr;
        for(auto *b:panel.findChildren<QToolButton*>("spikeTriggerLink")){
            if(b->isVisible() && b->property("lane").toInt()==901)shortcut=b;
        }
        if(!check(shortcut && shortcut->text().contains("ADC 225 · R2") && shortcut->text().contains("2 次"),
                  "first cross-page hit and count visible without opening menu"))return false;
        shortcut->click();
        if(!check(panel.m_slotPages->currentIndex()==3 && panel.m_selectedLane==901 &&
                  panel.m_detailWindow->isVisible(),"selecting a trigger reveals its page and retained waveform"))return false;
        panel.m_detailWindow->close();panel.clearAll();
        if(!check(grid->m_triggerCounts.isEmpty() && !panel.m_triggered->isEnabled() && shortcut->isHidden() && !panel.m_slotPages->tabText(3).contains("1 路"),
                  "clearing retention also clears cross-page trigger labels"))return false;
        panel.m_phaseOffset->setCurrentIndex(0);panel.m_slotPages->setCurrentIndex(3);
        auto click=[&](QPointF pt,QEvent::Type type){
            QMouseEvent ev(type,pt,pt,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(grid,&ev);
        };
        auto r=grid->cellRect(1023);
        click({r.x+r.w*.5,r.y+r.h*.5},QEvent::MouseButtonPress);
        if(!check(panel.m_selectedLane==1023 && panel.m_gridCaption->text().contains("1023"),"last TDM channel selected by mouse"))return false;
        if(!output.isEmpty()){QApplication::processEvents();panel.grab().save(output+".all.png");}
        if(!check(pick("28-31",1023,true) && grid->m_visibleLanes==QVector<int>({28,29,30,31,1023}),
                  "mixed-parity custom TDM lanes retained"))return false;
        panel.followSharedObservation();group.setChannels({{4,2}});
        if(!check(visible(5),"following an independent observation window never overwrites custom grid"))return false;
        r=grid->cellRect(30);click({r.x+r.w*.5,r.y+r.h*.5},QEvent::MouseButtonDblClick);
        if(!check(panel.m_detailWindow->isVisible() && panel.m_selectedLane==30,"filtered double click opens actual lane"))return false;
        panel.m_detailWindow->hide();click({0,0},QEvent::MouseButtonDblClick);
        if(!check(!panel.m_detailWindow->isVisible(),"blank margin must not reopen stale selection"))return false;
        if(!check(pick("0-1023",-1,false) && visible(5),"cancel preserves custom group"))return false;
        panel.m_slotPages->setCurrentIndex(0);
        if(!check(pick("4-1023",-1,true) && visible(252) && grid->m_effColumns==16 && grid->m_rows==16 &&
                  grid->laneAt(grid->groupSlot(0,1).center())<0,"large custom selection leaves the excluded ADC empty"))return false;
        scope->setCurrentIndex(2);
        if(!check(grid->m_visibleLanes==QVector<int>{18},"explicit shared scope uses its slots"))return false;
        group.setChannels({});
        if(!check(grid->m_visibleLanes.isEmpty(),"empty shared scope not replaced with all"))return false;
        scope->setCurrentIndex(1);hub.tdmContext()->setEnabled(false);
        if(!check(grid->m_visibleLanes==QVector<int>({0,7,8,255}),"direct custom selection survives mode switch"))return false;
        if(!check(pick("0-254",-1,true) && visible(255),"main custom list is not limited to 128 watch lanes"))return false;
        panel.setObservationGroup({42});
        if(!check(visible(255),"editing the pop-out list must not truncate the main selection"))return false;
        panel.shutdown();
        SpikePanel again(&config);
        if(!check(again.m_displayCount==256,"relaunch defaults to full array"))return false;
        again.m_observationSource->setCurrentIndex(1);
        if(!check(again.m_displayCount==255,"saved custom selection can be restored explicitly"))return false;
        again.shutdown();return true;
    }

    static bool spikeRetentionTdm(const QString &output) {
        QTemporaryDir dir; ConfigManager config(dir.filePath("spike.ini"));
        SessionHub hub;
        SpikePanel panel(&config); panel.setSessionHub(&hub);
        panel.resize(1450, 900); panel.show();
        if (!check(!panel.m_tdmCheck->isChecked() && !panel.m_tdmPhaseCombo->isEnabled(), "initial non-TDM controls")) return false;
        panel.m_tdmCheck->setChecked(true);
        if (!check(hub.tdmContext()->enabled() && panel.currentConfig().tdmEnabled &&
            panel.laneCount() == 1024 && panel.m_store.channels() == 1024 &&
            panel.procSampleRate() == hub.sampleRate() / 4, "UI enables four-phase demux, 512 lanes and fs/4")) return false;
        for (int lane = 0; lane < 512; ++lane)
            if (!check(panel.thresholdKeyForLane(lane) == lane, "stable full-phase electrode identities")) return false;
        QVector<float> snippet(panel.m_store.snippetLength(), 1e-6f);
        panel.m_store.addSnippet(0, snippet.constData());
        panel.m_tdmPhaseCombo->setCurrentIndex(1);
        if (!check(!hub.tdmContext()->pair02() && !panel.currentConfig().tdmPair02 && panel.m_store.totalSpikes(0) == 1,
            "display pair changes never relabel or clear full-phase storage")) return false;
        for (int lane = 0; lane < 512; ++lane)
            if (!check(panel.thresholdKeyForLane(lane) == lane, "identity independent of displayed phase pair")) return false;
        hub.tdmContext()->setState(false, true);
        if (!check(!panel.m_tdmCheck->isChecked() && panel.m_tdmPhaseCombo->currentIndex() == 0 &&
            !panel.m_tdmPhaseCombo->isEnabled() && panel.m_store.channels() == 256, "external page/replay context updates controls")) return false;
        QTcpServer reserve; reserve.listen(QHostAddress::LocalHost, 0); const int port = reserve.serverPort(); reserve.close();
        DummyStreamServer dummy;
        if (!check(dummy.start(port, port), "local dummy starts")) return false;
        if (!check(hub.start("127.0.0.1", port, port, "ctre", 20000), "local stream starts")) return false;
        panel.onActivated();
        if (!check(spinUntil([&]() { return panel.m_framesProcessed > 500; }, 5000), "retention worker receives frames")) return false;
        panel.m_tdmCheck->setChecked(true);
        if(!check(!panel.m_running,"TDM starts blocked until mapping reviewed"))return false;
        panel.m_phaseConfirmed->setChecked(true);
        if (!check(panel.m_running && panel.m_store.channels() == 1024 && panel.currentConfig().proc.sampleRate == 5000 &&
            spinUntil([&]() { return panel.m_framesProcessed > 500; }, 5000), "running worker restarts in TDM")) return false;
        panel.m_tdmPhaseCombo->setCurrentIndex(1);
        if (!check(panel.m_running && !panel.currentConfig().tdmPair02 &&
            spinUntil([&]() { return panel.m_framesProcessed > 500; }, 5000), "running worker switches phase pair")) return false;
        panel.onDeactivated(); hub.stop();
        panel.m_tdmCheck->setChecked(false); panel.m_tdmCheck->setChecked(true);
        QCoreApplication::processEvents();
        if (!output.isEmpty()) panel.grab().save(output);
        panel.shutdown(); return true;
    }
    static bool sweepZoom(const QString &output) {
        SweepWaveformView view; view.resize(920,500); view.setChannels({9,10}); view.setSampleRate(10000);
        view.setTimeSpanSeconds(1); view.setVoltageMid(0);view.setYFullScaleVolts(.1); view.show(); QCoreApplication::processEvents();
        QVector<QVector<double>> samples(2,QVector<double>(6000));
        for(int i=0;i<6000;++i){samples[0][i]=.02*std::sin(i*.1);samples[1][i]=.01*std::cos(i*.1);}
        view.appendBatch(samples);
        if(!check(view.zoomRegion(QRect(180,30,200,120)) && view.isZoomed(),"sweep selection zooms stored samples"))return false;
        const auto count=view.m_totalSamples; view.appendBatch(samples);
        if(!check(view.m_totalSamples==count,"snapshot freezes only view ingestion"))return false;
        if(!output.isEmpty()) view.grab().save(output);
        view.resetZoom();
        if(!check(!view.isZoomed(),"return to sweep"))return false;
        view.appendBatch(samples);view.appendBatch(samples);
        const int cursor=view.m_writeX;
        if(!check(!view.zoomRegion(QRect(52+cursor-20,30,50,120)),"reject selection across sweep wrap/gap"))return false;
        view.setYFullScaleVolts(500e-6);
        if (!check(!view.m_hasData && view.m_writeX == 0 && view.m_totalSamples == 0,
                   "changing amplitude span drops pixels and samples of the old sweep")) return false;
        view.setInputReferredVoltage(true);
        for (auto &lane : samples) for (double &sample : lane) sample *= .01;
        view.appendBatch(samples);
        if (!check(view.zoomRegion(QRect(180,30,200,120)) && view.isZoomed(),
                   "input-equivalent microvolt snapshot opens")) return false;
        view.resetZoom();
        view.setChannels(QVector<int>(64,0));view.setSampleRate(500000);view.setTimeSpanSeconds(30);
        return check(qint64(view.m_sampleCapacity)*64*sizeof(float)<=64LL*1024*1024,"bounded snapshot cache");
    }
    static bool linkedMonitor(const QString &output) {
        QTemporaryDir dir;ConfigManager cfg(dir.filePath("linked.ini"));NetworkState network("127.0.0.1",1,1);SessionHub hub;
        QStackedWidget pages;
        SweepPlotPanel sweep(&cfg,&network);sweep.setSessionHub(&hub);
        SpikePanel spike(&cfg);spike.setSessionHub(&hub);
        pages.addWidget(&sweep);pages.addWidget(&spike);pages.setCurrentWidget(&spike);pages.resize(1400,950);pages.show();
        spike.m_threshModeCombo->setCurrentIndex(1);spike.m_threshSpin->setValue(5);
        QObject::connect(&sweep,&SweepPlotPanel::observeChannelRequested,&spike,&SpikePanel::observeChannel);
        QObject::connect(&spike,&SpikePanel::channelFocused,&sweep,&SweepPlotPanel::focusChannel);
        QTcpServer reserve;reserve.listen(QHostAddress::LocalHost,0);const int port=reserve.serverPort();reserve.close();
        DummyStreamServer dummy;dummy.setWaveform(DummyWaveform::Spike);
        if(!dummy.start(port,port)||!hub.start("127.0.0.1",port,port,"ctre",20000))return false;
        spike.observeChannel(123,true);
        spike.observeChannel(120,true);spike.observeChannel(121,true);spike.observeChannel(122,true);
        if(!check(spike.m_eleGroup==QVector<int>({123,120,121,122}) && !spike.m_running,"cross-phase group keeps order and waits for mapping confirmation"))return false;
        spinUntil([&](){return hub.state()==SessionHub::State::Live;},5000);
        spike.m_phaseConfirmed->setChecked(true);
        spike.onDeactivated();
        pages.setCurrentWidget(&sweep);QCoreApplication::processEvents();
        if(!check(spike.m_running && spike.m_observation->isVisible(),"observation group survives page deactivation"))return false;
        if(!check(spinUntil([&](){return spike.m_observation->m_wave->m_hasData && spike.m_store.totalSpikes(123)>0;},5000),"group time traces and snippets both update"))return false;
        hub.tdmContext()->setPair02(false);
        if(!check(spike.m_observation->group()==QVector<int>({123,120,121,122}),"display pair cannot replace pinned channels"))return false;
        spike.m_yScaleSpin->setValue(500);
        spike.setObservationGroup({120,121,122,123,124,125,126,127});
        spinUntil([&](){return spike.m_observation->m_wave->m_totalSamples>4500;},4000);
        if(!output.isEmpty())spike.m_observation->grab().save(output);
        const auto titles=spike.m_observation->findChildren<QLabel*>(QStringLiteral("observationChannelTitle"));
        if(!check(titles.size()==8,"one readable title per observation cell"))return false;
        for(auto *title:titles)if(!check(title->isVisible()&&title->width()>=80,"channel title never collapses to zero width"))return false;
        spike.m_observation->resize(1000,750);QCoreApplication::processEvents();
        spinUntil([&](){return spike.m_observation->m_wave->m_totalSamples>3500;},3000);
        if(!output.isEmpty())spike.m_observation->grab().save(output+QStringLiteral(".compact.png"));
        for(auto *title:titles)if(!check(title->width()>=80,"compact window preserves channel titles"))return false;
        spike.m_observation->m_freeze->setChecked(true);
        const auto frozen=spike.m_observation->m_wave->m_totalSamples;
        spinUntil([](){return false;},250);
        if(!check(spike.m_observation->m_wave->m_totalSamples==frozen && spike.m_running,"synchronous freeze does not stop detection"))return false;
        spike.invalidatePhase("test phase fault");
        if(!check(!spike.m_running&&!spike.m_phaseConfirmed->isChecked()&&!spike.m_observation->m_wave->m_hasData,"phase fault invalidates confirmation and clears visible data"))return false;
        spike.observeChannel(17,false);
        if(!check(spike.m_selectedLane==17 && !hub.tdmContext()->enabled() && spike.m_adcGroup==QVector<int>{17},"separate ADC observation group"))return false;
        spike.m_observation->close();QCoreApplication::processEvents();
        if(!check(spike.m_running && !spike.m_refreshTimer.isActive(),"closing hidden monitor stops painting but retains the session detector"))return false;
        hub.stop();spike.shutdown();sweep.shutdown();return true;
    }
    static bool observationWorkflow(const QString &output) {
        QTemporaryDir dir;ConfigManager cfg(dir.filePath("workflow.ini"));NetworkState network("127.0.0.1",1,1);
        SessionHub hub;hub.tdmContext()->setState(true,true);
        ObservationGroup group;
        SweepPlotPanel sweep(&cfg,&network);sweep.setSessionHub(&hub);sweep.setObservationGroup(&group);
        SpikePanel spike(&cfg);spike.setSessionHub(&hub);spike.setSharedObservationGroup(&group);
        spike.resize(820,420);spike.show();QCoreApplication::processEvents();
        auto *controls=spike.findChild<QScrollArea*>("spikeRetentionControls");
        if(!check(controls && controls->isAncestorOf(spike.m_btnPause) && controls->isAncestorOf(spike.m_btnClear)
                  && controls->isAncestorOf(spike.m_observationSource),"retention actions are in the left sidebar"))return false;
        if(!check(controls->geometry().right()<spike.m_grid->mapTo(&spike,QPoint()).x() &&
                  spike.height()==420 && controls->verticalScrollBar()->maximum()>0,"compact retention sidebar scrolls beside plot"))return false;
        spike.m_btnPause->click();
        if(!check(spike.m_paused,"relocated pause button still works"))return false;
        spike.m_btnPause->click();
        const auto local=sweep.m_chEdit->text();
        spike.m_phaseOffset->setCurrentIndex(1);
        group.add({{17,3},{21,0}});
        if(!check(sweep.displayLanes()==QVector<int>({71,84}),"sweep exact mixed-parity slots"))return false;
        if(!check(spike.m_observation->group()==QVector<int>({68,85}),"observation window applies its offset once"))return false;
        sweep.focusChannel(71,true);spike.focusRelativeChannel(71,true);
        if(!check(sweep.m_focusChannel->value()==71 && spike.m_selectedLane==68 && hub.tdmContext()->pair02(),"cross-page focus preserves pair and exact relative address"))return false;
        sweep.m_observationSource->setCurrentIndex(1);spike.m_observationSource->setCurrentIndex(1);
        group.setChannels({{11,1}});
        if(!check(sweep.m_chEdit->text()==local && !sweep.usingSharedGroup() && !spike.usingSharedGroup(),"local selectors stay independent"))return false;
        if(!output.isEmpty()){
            ThemeManager theme;theme.apply(QStringLiteral("light"));
            const auto p=theme.currentPalette();
            spike.setWaveTheme({{"plotBg",p.plotBg.name()},{"grid",p.plotGrid.name()},{"axis",p.plotAxis.name()},
                                {"border",p.cardBorder.name()},{"wave",p.plotWave.name()}});
            spike.followSharedObservation();spike.showObservationGroup();QCoreApplication::processEvents();
            spike.resize(1180,720);QCoreApplication::processEvents();
            if(!check(spike.grab().save(output+QStringLiteral(".panel.png")),"save retention sidebar capture"))return false;
            spike.resize(820,420);QCoreApplication::processEvents();
            if(!check(spike.grab().save(output+QStringLiteral(".compact.png")),"save compact retention sidebar capture"))return false;
            spike.m_observation->grab().save(output);
            spike.m_observation->close();
        }
        return true;
    }
    static bool phaseGuard() {
        for (int width : {2,4}) for(int mode=0;mode<4;++mode){
            SpikeDetectConfig cfg;cfg.tdmEnabled=true;cfg.tdmAllPhases=true;cfg.guardTdmIdentity=true;cfg.tdmPhaseOffset=1;
            cfg.proc.sampleRate=5000;cfg.proc.notchHz=0;cfg.proc.highpassHz=100;cfg.proc.spikeLowpassHz=2000;
            cfg.proc.absoluteThreshold=true;cfg.proc.absThresholdV=-.02;cfg.proc.refractoryMs=10;
            auto queue=std::make_shared<ThreadSafeQueue<QByteArray>>(128);SpikeSnippetStore store;store.configure(1024,33,8);
            std::atomic_bool stop{false},fault{false};SpikeDetectWorker worker(queue,&store,&stop,cfg);
            QObject::connect(&worker,&SpikeDetectWorker::phaseFault,[&](const QString &){fault=true;});worker.start();
            for(int base=0;base<2048;base+=64){QByteArray block(64*1024,'\0');for(int f=0;f<64;++f){const int frame=base+f;
                for(int ch=0;ch<256;++ch){int ts=frame;if(mode==1&&frame==1500)--ts;if(mode==2&&frame==1500&&ch==1)--ts;
                    const int rel=frame-1000;const int phase=(frame+(mode==3&&frame>=1500?1:0))%4;
                    const double v=ch==1 ? .7+.05*phase : (ch==0&&phase==2&&rel>=0&&rel<40)?.9-.1*std::sin(M_PI*rel/40):.9;
                    qToLittleEndian<quint32>(((quint32(ts)&(width==2?15u:0xfffffu))<<12)|quint32(qRound(v*4096/1.8)),reinterpret_cast<uchar*>(block.data())+f*1024+ch*4);
                }}StreamBlockInfo info; info.wordBytes=width; queue->push(block,false,nullptr,info);}
            spinUntil([&](){return worker.isFinished()||queue->size()==0;},5000);QThread::msleep(50);stop=true;queue->wakeAll();worker.wait();
            if(!check(bool(fault)==(mode==1||mode==2),"guard detects counter faults, not invisible payload-only phase rotation"))return false;
            if(mode==0 && !check(store.totalSpikes(3)==1 && store.totalSpikes(2)==0,"manual offset maps known injected phase without changing IDs"))return false;
        }
        return true;
    }
    static bool diagnosticParameters(const QString &output) {
        QTemporaryDir dir; ConfigManager config(dir.filePath("params.ini"));
        NetworkState network("127.0.0.1", 1, 1); SessionHub hub;
        ChipDiagnosticsPanel panel(&config, &network, &hub);
        panel.resize(1320, 950); panel.show(); QCoreApplication::processEvents();
        if (!check(panel.m_duration->isVisible() && panel.m_low->isVisible() && panel.m_high->isVisible() &&
            panel.m_filterHp->isVisible() && panel.m_charts->currentWidget() == panel.m_psdPlot, "main page exposes capture, band, filters and spectrum")) return false;
        panel.m_duration->setValue(12);
        if (!check(panel.options().seconds == 12, "capture duration propagated")) return false;
        auto measured = makeNoise(false);
        panel.m_noiseOptions = measured.options; panel.m_noise = measured.rows; panel.m_noiseComplete = true;
        panel.m_frames = measured.frames; panel.m_noiseStale = false;
        const auto raw = panel.m_noise[1].probeVolts;
        panel.m_fs->setValue(8192); panel.m_low->setValue(200); panel.m_high->setValue(2000);
        panel.reintegrateNoise(); const double wide = panel.m_noise[1].bandRms;
        panel.m_high->setValue(500);
        if (!check(panel.m_noise[1].bandRms < wide * 0.02 && panel.m_noiseOptions.bandHigh == 500 &&
            panel.m_noise[1].probeVolts == raw, "reintegrate existing PSD without recapture or raw mutation")) return false;
        panel.m_high->setValue(2000); panel.selectLane(1);
        panel.m_filterHp->setValue(500); panel.m_filterLp->setValue(1500);
        panel.m_filterOrder->setCurrentIndex(1); panel.m_filterNotch->setCurrentIndex(1);
        if (!check(spinUntil([&]() { return panel.m_probeResult.ok && panel.m_probeResult.config.filterOrder == 4 && panel.m_probeResult.config.notchHz == 50; }, 5000), "UI parameters reach actual filter")) return false;
        if (!check(panel.m_noise[1].bandRms == wide && panel.m_probeResult.lowpassHz == 1500 &&
            panel.m_probeResult.highpassHz == 500, "filter does not change original integration statistics")) return false;
        const auto report = spikeProbeJson(panel.m_probeResult);
        if (!check(report.value("notch_hz").toInt() == 50 && report.value("filter_order_per_section").toInt() == 4, "filter settings exported")) return false;
        panel.saveOptions();
        if (!output.isEmpty()) panel.grab().save(output);
        panel.m_filterHp->setValue(2000);
        if (!check(spinUntil([&]() { return !panel.m_probeResult.error.isEmpty(); }, 5000) && !panel.m_probeResult.ok, "invalid filter rejected")) return false;
        panel.shutdown();
        SpikeProbeConfig cfg; cfg.enabled=false;
        auto source=probeBackground(cfg.sampleRate,cfg.gain,20);
        const auto a=evaluateSpikeProbe(source,cfg);
        cfg.lowpassHz=1000; const auto b=evaluateSpikeProbe(source,cfg);
        if (!check(a.ok && b.ok && b.backgroundRmsUv < a.backgroundRmsUv*.7 && b.originalV == a.originalV, "lowpass changes processed RMS, raw immutable")) return false;
        return true;
    }
    static bool populationBackground() {
        NoiseDiagnosticOptions options; options.frameRate = 20000; options.calibratedGain = 187.35;
        QVector<NoiseDiagnosticRow> rows(4);
        for (int ch = 0; ch < rows.size(); ++ch) {
            auto &row = rows[ch]; row.samples = 20000; row.windows = 8;
            row.severity = 1; row.inputGainKnown = true; row.gain = 187.35;
            row.inputRms = QVector<double>{10e-6, 20e-6, 90e-6, 1000e-6}[ch];
            for (int i = 0; i < 20000; ++i)
                row.probeVolts << float((2048 + qRound(20 * std::sin(i * 2 * M_PI * 1100 / 20000))) * (1.8 / 4096));
        }
        rows[3].severity = 3;
        const auto original = rows[1].probeVolts;
        const auto raw = prepareProbeBackground(rows, options, 1, 0);
        const auto median = prepareProbeBackground(rows, options, 1, 1);
        const auto mean = prepareProbeBackground(rows, options, 1, 2);
        if (!check(raw.volts == original && median.error.isEmpty() && mean.error.isEmpty(), "background construction") ||
            !check(std::abs(median.metadata.value("target_rms_uv").toDouble() - 20) < 1e-8 &&
                   std::abs(mean.metadata.value("target_rms_uv").toDouble() - 40) < 1e-8, "median and arithmetic mean RMS, invalid row excluded")) return false;
        for (const auto &r : {median, mean}) {
            const double target = r.metadata.value("target_rms_uv").toDouble();
            if (!check(std::abs(r.metadata.value("achieved_rms_uv").toDouble() / target - 1) < 0.02, "quantized background hits requested floor")) return false;
            for (float v : r.volts) if (!check(std::abs(v * (4096.0 / 1.8) - std::round(v * (4096.0 / 1.8))) < 0.001, "background lies on ADC grid")) return false;
        }
        if (!check(rows[1].probeVolts == original, "normalization leaves measurement untouched")) return false;
        rows[3].severity = 1; rows[3].inputRms = 40e-6;
        const auto even = prepareProbeBackground(rows, options, 1, 1);
        if (!check(std::abs(even.metadata.value("target_rms_uv").toDouble() - 30) < 1e-8, "even median averages middle values")) return false;
        for (auto &row : rows) row.severity = 3;
        return check(!prepareProbeBackground(rows, options, 1, 2).error.isEmpty(), "invalid population rejected");
    }
    static bool measuredFile() {
        QTemporaryDir dir;
        const QString path = dir.filePath("fixture.nnoise");
        QByteArray payload(16384 * 512, '\0');
        for (int i = 0; i < 16384; ++i) for (int ch = 0; ch < 256; ++ch)
            qToLittleEndian<quint16>(2048 + (i * 7 + ch * 13) % 17, reinterpret_cast<uchar *>(payload.data()) + (i * 256 + ch) * 2);
        QJsonObject meta{{"schema", "nl-measured-noise-v1"}, {"encoding", "u16le_adc12_frame_major"},
            {"frames", 16384}, {"channels", 256}, {"sample_rate_hz", 12000}, {"gain", 187.35},
            {"payload_sha256", QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex())}};
        auto write = [&](const QByteArray &bytes) {
            QFile f(path); if (!f.open(QIODevice::WriteOnly)) return false;
            const auto json = QJsonDocument(meta).toJson(QJsonDocument::Compact);
            QByteArray header(12, '\0'); header.replace(0, 8, "NLNOISE1");
            qToLittleEndian<quint32>(json.size(), reinterpret_cast<uchar *>(header.data()) + 8);
            return f.write(header) == 12 && f.write(json) == json.size() && f.write(bytes) == bytes.size();
        };
        if (!write(payload)) return false;
        auto result = readMeasuredNoiseFile(path);
        if (!check(result.error.isEmpty() && result.data && result.data->frames == 16384, "fixture loads")) return false;
        const auto &row = result.data->rows[19];
        if (!check(row.probeFirstSample == 4384 && row.probeVolts.size() == 12000 && row.gain == 187.35,
            "rate, gain, retained sample origin")) return false;
        for (int i = 0; i < row.probeVolts.size(); ++i) {
            const double expected = (2048 + ((i + 4384) * 7 + 19 * 13) % 17) * (1.8 / 4096.0);
            if (!check(std::abs(row.probeVolts[i] - expected) < 1e-7, "exact frame/channel order")) return false;
        }
        if (!write(payload.left(payload.size() - 2)) || !check(!readMeasuredNoiseFile(path).error.isEmpty(), "truncation rejected")) return false;
        auto changed = payload; changed[0] = char(changed[0] ^ 1);
        if (!write(changed) || !check(readMeasuredNoiseFile(path).error.contains("checksum"), "corruption rejected")) return false;
        changed = payload; changed[1] = char(0x80);
        if (!write(changed) || !check(readMeasuredNoiseFile(path).error.contains("12-bit"), "out-of-range code rejected")) return false;
        meta["sample_rate_hz"] = 16384;
        if (!write(payload) || !check(readMeasuredNoiseFile(path).error.isEmpty(), "exactly one second accepted")) return false;
        meta["sample_rate_hz"] = 0;
        if (!write(payload) || !check(!readMeasuredNoiseFile(path).error.isEmpty(), "invalid rate rejected")) return false;
        return true;
    }
    static bool measured(const QString &path, const QString &output, bool sweep) {
        QTemporaryDir dir;
        ConfigManager config(dir.filePath(QStringLiteral("test.ini")));
        NetworkState network(QStringLiteral("127.0.0.1"), 1, 1); SessionHub hub;
        QMainWindow window;
        window.setWindowTitle(QStringLiteral("Measured Noise / Dummy Spike - Offline"));
        ChipDiagnosticsPanel panel(&config, &network, &hub);
        window.setCentralWidget(&panel);
        ThemeManager theme; theme.apply(QStringLiteral("light")); panel.setTheme(theme.currentPalette());
        panel.importNoiseFile(path);
        if (!check(spinUntil([&]() { return !panel.isBusy(); }, 30000), "file import completes")) return false;
        if (!check(panel.m_noiseComplete && panel.m_noise.size() == 256, qPrintable(panel.m_status->text())) ||
            !check(!hub.isRunning() && panel.m_registers.isEmpty(), "offline import does not access SPI/stream") ||
            !check(panel.m_noiseProvenance.value("source_timestamp_valid").toBool() == false &&
                   !panel.m_noiseOptions.checkTimestamp, "do not invent original timestamps")) return false;
        panel.m_probeAmplitude->setValue(150); panel.m_probeWidth->setValue(1.6);
        panel.m_probeRate->setValue(10); panel.m_probeSigma->setValue(4.5);
        panel.m_probeEnabled->setChecked(true); panel.m_probeRefractory->setValue(2);
        QVector<int> order;
        for (int ch = 0; ch < 256; ++ch) order << ch;
        std::sort(order.begin(), order.end(), [&](int a, int b) { return panel.m_noise[a].inputRms < panel.m_noise[b].inputRms; });
        const int representative = order[128];
        panel.selectLane(representative); window.resize(1320, 850); window.show();
        panel.m_charts->setCurrentIndex(2);
        if (!check(spinUntil([&]() { return panel.m_probeResult.ok && panel.m_probeResultLane == representative; }, 5000), "measured background reaches GUI probe")) return false;
        if (!sweep) {
            panel.m_backgroundMode->setCurrentIndex(1);
            if (!check(spinUntil([&]() { return panel.m_probeResult.ok && panel.m_probeResult.backgroundSource.value("mode") == "population_median_rms"; }, 5000), "median background preview")) return false;
            while (window.isVisible()) { QCoreApplication::processEvents(); QThread::msleep(10); }
            window.takeCentralWidget(); panel.shutdown(); return true;
        }
        QDir().mkpath(output);
        auto saveJson = [&](const QString &name, const QJsonObject &value) {
            QFile file(QDir(output).filePath(name));
            if (!file.open(QIODevice::WriteOnly)) return false;
            const auto bytes = QJsonDocument(value).toJson(); return file.write(bytes) == bytes.size();
        };
        QJsonArray population;
        const auto untouched = panel.m_noise[representative].probeVolts;
        for (int mode : {1, 2}) {
            panel.m_backgroundMode->setCurrentIndex(mode);
            const QString expected = mode == 1 ? "population_median_rms" : "population_mean_rms";
            if (!check(spinUntil([&]() { return panel.m_probeResult.ok && panel.m_probeResult.backgroundSource.value("mode") == expected; }, 5000), "population background computed")) return false;
            const auto &r = panel.m_probeResult;
            auto meta = r.backgroundSource;
            if (!check(std::abs(meta.value("achieved_rms_uv").toDouble() / meta.value("target_rms_uv").toDouble() - 1) < 0.01,
                       "measured population floor within one percent after quantization")) return false;
            meta["matched"] = r.matched; meta["missed"] = r.missed;
            meta["extra"] = r.extra; meta["spike_amplitude_uv"] = r.config.amplitudeUv;
            population.append(meta);
            window.grab().save(QDir(output).filePath(mode == 1 ? "median_floor.png" : "mean_floor.png"));
            if (mode == 2) {
                window.resize(920, 760); QCoreApplication::processEvents();
                window.grab().save(QDir(output).filePath("mean_floor_compact.png"));
                if (!check(window.width() == 920, "background selector fits compact viewport")) return false;
                window.resize(1320, 850);
            }
        }
        if (!saveJson("population_backgrounds.json", {{"results", population}}) ||
            !check(panel.m_noise[representative].probeVolts == untouched, "UI background modes preserve measured samples")) return false;
        panel.m_backgroundMode->setCurrentIndex(0);
        if (!check(spinUntil([&]() { return panel.m_probeResult.ok && panel.m_probeResult.backgroundSource.value("mode") == "original_channel"; }, 5000), "return to original background")) return false;
        window.grab().save(QDir(output).filePath("measured_spike_150uv.png"));
        const auto beforeColors = panel.m_probeResult.detectedSamples;
        panel.m_showProbeTemplate->setChecked(false);
        if (!check(panel.m_probeResult.detectedSamples == beforeColors, "template visibility never changes detector results")) return false;
        panel.m_showProbeTemplate->setChecked(true);
        theme.apply(QStringLiteral("dark")); panel.setTheme(theme.currentPalette());
        if (!check(spinUntil([&]() { return panel.m_probeResult.ok; }, 5000), "dark theme probe ready")) return false;
        panel.m_timePlot->setXRange(55, 60); QCoreApplication::processEvents();
        window.grab().save(QDir(output).filePath("spike_colors_dark_zoom.png"));
        panel.m_probeView->setCurrentIndex(2); panel.m_timePlot->setXRange(55, 60); QCoreApplication::processEvents();
        window.grab().save(QDir(output).filePath("spike_colors_unfiltered.png"));
        panel.m_probeView->setCurrentIndex(0);
        theme.apply(QStringLiteral("light")); panel.setTheme(theme.currentPalette());
        if (!check(spinUntil([&]() { return panel.m_probeResult.ok; }, 5000), "return to light theme")) return false;
        if (!saveJson("representative_probe.json", panel.report())) return false;
        panel.m_probeAmplitude->setValue(50);
        if (!check(spinUntil([&]() { return panel.m_probeResult.ok && panel.m_probeResult.config.amplitudeUv == 50; }, 5000), "amplitude update")) return false;
        window.grab().save(QDir(output).filePath("measured_spike_50uv.png"));
        panel.selectLane(77);
        if (!check(spinUntil([&]() { return panel.m_probeResult.ok && panel.m_probeResultLane == 77; }, 5000), "CH77 retained")) return false;
        window.grab().save(QDir(output).filePath("ch77_spike_50uv.png"));
        const auto detectionBeforeViewChange = panel.m_probeResult.detectedSamples;
        panel.m_probeView->setCurrentIndex(2); panel.m_probeWindow->setCurrentIndex(2);
        QCoreApplication::processEvents();
        window.grab().save(QDir(output).filePath("ch77_unfiltered_input_ac.png"));
        if (!check(panel.m_probeResult.detectedSamples == detectionBeforeViewChange, "raw AC view does not rerun or change detection")) return false;
        window.resize(920, 760); QCoreApplication::processEvents();
        window.grab().save(QDir(output).filePath("measured_compact.png"));
        if (!check(window.width() == 920, "import control fits compact view")) return false;
        panel.m_probeView->setCurrentIndex(0); panel.m_probeWindow->setCurrentIndex(0);
        window.resize(1320, 850); panel.selectLane(109); panel.m_probeEnabled->setChecked(false);
        if (!check(spinUntil([&]() { return panel.m_probeResult.ok && panel.m_probeResultLane == 109 && !panel.m_probeResult.config.enabled; }, 5000), "background-only GUI control")) return false;
        window.grab().save(QDir(output).filePath("ch109_background_only.png"));
        if (!saveJson("ch109_background_only.json", panel.report())) return false;
        QJsonArray metrics;
        for (int ch = 0; ch < 256; ++ch) {
            const auto &row = panel.m_noise[ch]; const auto original = row.probeVolts;
            SpikeProbeConfig cfg; cfg.sampleRate = panel.m_noiseOptions.laneRate(); cfg.gain = row.gain;
            for (double amplitude : {0.0, 25.0, 50.0, 75.0, 100.0, 150.0, 200.0}) {
                cfg.enabled = amplitude > 0; cfg.amplitudeUv = cfg.enabled ? amplitude : 150;
                const auto result = evaluateSpikeProbe(original, cfg);
                if (!check(result.ok, qPrintable(result.error)) || !check(row.probeVolts == original, "archive buffer immutable")) return false;
                if (!cfg.enabled && !check(result.originalV == result.mixedV && result.injectedPeaks.isEmpty(), "pure background control")) return false;
                metrics.append(QJsonObject{{"channel", ch}, {"amplitude_uv", amplitude}, {"matched", result.matched},
                    {"missed", result.missed}, {"injected", result.injectedPeaks.size()},
                    {"extra_candidates", result.extra}, {"background_candidates", result.backgroundDetections.size()},
                    {"background_overlap_hits", result.overlaps}, {"clipped_samples", result.clipped},
                    {"background_rms_uv_300_6000", result.backgroundRmsUv}, {"threshold_uv", result.thresholdUv},
                    {"noise_rms_uv_200_5000", row.inputRms * 1e6}, {"filtered_peak_to_noise", result.peakToNoise},
                    {"source_first_sample", double(row.probeFirstSample) + panel.m_noiseProvenance.value("skipped_source_frames").toDouble()},
                    {"samples", original.size()}});
            }
        }
        if (!saveJson("all_channel_sweep.json", {{"source", panel.m_noiseProvenance}, {"representative_channel", representative},
            {"sample_rate_hz", panel.m_noiseOptions.frameRate}, {"gain", panel.m_noiseOptions.calibratedGain},
            {"width_ms", 1.6}, {"rate_hz", 10}, {"threshold_sigma", 4.5}, {"refractory_ms", 2}, {"results", metrics}})) return false;
        const auto saved = panel.m_noise[0].probeVolts;
        panel.importNoiseFile(QDir(output).filePath("missing.nnoise"));
        if (!check(spinUntil([&]() { return !panel.isBusy(); }, 5000) && panel.m_noise[0].probeVolts == saved,
                   "failed import preserves previous measurement")) return false;
        auto cancel = std::make_shared<std::atomic_bool>(true);
        if (!check(readMeasuredNoiseFile(path, cancel).error == "Cancelled", "cancellable import")) return false;
        window.takeCentralWidget(); panel.shutdown(); return true;
    }
    static QString endpointFor(const NetworkState &network) {
        return QStringLiteral("%1:%2 / %3").arg(network.host()).arg(network.port()).arg(network.dataPort());
    }
    static bool acquisition(bool highRate = false, bool streamOnly = false) {
        QTcpServer ports; ports.listen(QHostAddress::LocalHost, 0); const int port = ports.serverPort(); ports.close();
        DummyStreamServer dummy;
        QTcpServer fastServer; QTimer fastTimer; QPointer<QTcpSocket> fastSocket;
        quint32 frameCounter = 0, random = 17;
        int unexpectedCommands = 0;
        if (!highRate && !streamOnly) { if (!dummy.start(port, port)) return false; }
        else {
            if (!fastServer.listen(QHostAddress::LocalHost, port)) return false;
            QObject::connect(&fastServer, &QTcpServer::newConnection, &fastServer, [&]() {
                fastSocket = fastServer.nextPendingConnection();
                QObject::connect(fastSocket, &QTcpSocket::readyRead, &fastTimer, [&]() {
                    if (!fastSocket) return;
                    const auto command = fastSocket->readAll();
                    if (command.startsWith("ctre")) fastTimer.start();
                    else if (command.startsWith("stop")) fastTimer.stop();
                    else { ++unexpectedCommands; fastSocket->abort(); }
                });
                QObject::connect(fastSocket, &QTcpSocket::disconnected, fastSocket, &QObject::deleteLater);
            });
            fastTimer.setTimerType(Qt::PreciseTimer); fastTimer.setInterval(8);
            QObject::connect(&fastTimer, &QTimer::timeout, &fastServer, [&]() {
                if (!fastSocket || fastSocket->state() != QAbstractSocket::ConnectedState || fastSocket->bytesToWrite() > 1024 * 1024) return;
                const int batch = highRate ? 512 : 160;
                QByteArray frames(batch * 1024, '\0'); auto *p = reinterpret_cast<uchar *>(frames.data());
                for (int f = 0; f < batch; ++f, ++frameCounter) for (int ch = 0; ch < 256; ++ch) {
                    random = random * 1664525u + 1013904223u;
                    const quint32 code = 2048 + int((random >> 24) & 63) - 32;
                    qToLittleEndian<quint32>(((frameCounter & 0xfffff) << 12) | code, p + f * 1024 + ch * 4);
                }
                fastSocket->write(frames);
            });
        }
        QTemporaryDir dir; ConfigManager cfg(dir.filePath(QStringLiteral("test.ini")));
        NetworkState network(QStringLiteral("127.0.0.1"), port, port); SessionHub hub;
        ChipDiagnosticsPanel panel(&cfg, &network, &hub);
        if (!streamOnly) { panel.m_registers = goodRegisters(); panel.m_scanComplete = true; panel.m_scanPasses = 2; panel.m_stale = false; }
        panel.m_endpoint = endpointFor(network); panel.m_fs->setValue(highRate ? 61440 : 20000); panel.m_duration->setValue(highRate ? 2 : 1);
        if (highRate) { panel.m_tdm->setChecked(true); panel.m_fft->setCurrentIndex(2); }
        panel.m_timestamp->setChecked(true); panel.m_quiet->setChecked(true);
        if (streamOnly) panel.startPreflight(); else panel.startNoise();
        const bool done = spinUntil([&]() { return !panel.isBusy(); }, 10000);
        if (!done) panel.shutdown();
        std::cout << "capture frames=" << panel.m_frames << " gaps=" << panel.m_gaps
                  << " timestamp_errors=" << panel.m_tsErrors << " ingress_drop=" << panel.m_ingressDroppedFrames << '\n';
        const bool ok = check(done && panel.m_noiseComplete, qPrintable(panel.m_resultError)) &&
            check(panel.m_noise.size() == (highRate ? 1024 : 256) && panel.m_frames == (highRate ? 122880 : 20000), "SessionHub live capture end-to-end") &&
            check(panel.m_tsErrors == 0 && panel.m_gaps == 0 && panel.m_ingressDroppedFrames == 0, "dummy continuous and loss-free") &&
            check(!hub.isRunning(), "owned stream stopped after diagnostic") &&
            check(panel.m_queue == nullptr, "subscriber detached");
        if (streamOnly && !check(unexpectedCommands == 0 && panel.m_registers.isEmpty() && !panel.m_scanComplete &&
            panel.m_noise[0].inputGainKnown && panel.m_noise[0].gain == panel.m_gain->value(),
            "stream-only dummy works with no SPI commands and explicit user gain")) return false;
        panel.shutdown(); return ok;
    }
};
}

bool wireFormatCase(int width, bool dual, bool tagged);
bool dcTrackerCase();
bool dcFixtureCase(const QStringList &args);
bool d28Acceptance(const QString &,const QString &,const QString &);

bool filterBoundaryCases();
int main(int argc, char **argv) {
    QApplication app(argc, argv); app.setQuitOnLastWindowClosed(false);
    for (const auto *font : {"C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/msyhbd.ttc", "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/consola.ttf"})
        if (QFile::exists(QString::fromLatin1(font))) QFontDatabase::addApplicationFont(QString::fromLatin1(font));
    const QString test = app.arguments().value(1);
    bool ok = false;
    if (test == QStringLiteral("protocol")) ok = protocolCase();
    else if (test == QStringLiteral("psd")) ok = psdCase();
    else if (test == QStringLiteral("noise")) ok = noiseCase();
    else if (test == QStringLiteral("gui")) ok = ChipDiagnosticsTestAccess::gui(app.arguments().value(2));
    else if (test == QStringLiteral("measured_file")) ok = ChipDiagnosticsTestAccess::measuredFile();
    else if (test == QStringLiteral("population_background")) ok = ChipDiagnosticsTestAccess::populationBackground();
    else if (test == QStringLiteral("diagnostic_parameters")) ok = ChipDiagnosticsTestAccess::diagnosticParameters(app.arguments().value(2));
    else if (test == QStringLiteral("sweep_zoom")) ok = ChipDiagnosticsTestAccess::sweepZoom(app.arguments().value(2));
    else if (test == QStringLiteral("linked_monitor")) ok = ChipDiagnosticsTestAccess::linkedMonitor(app.arguments().value(2));
    else if (test == QStringLiteral("observation")) ok = ChipDiagnosticsTestAccess::observationWorkflow(app.arguments().value(2));
    else if (test == QStringLiteral("filter_boundaries")) ok = filterBoundaryCases();
    else if(test=="dc_tracker")ok=dcTrackerCase();
    else if(test=="tdm_dc_fixture")ok=dcFixtureCase(app.arguments());
    else if(test=="d28_fixture")ok=d28Acceptance(app.arguments().value(2),app.arguments().value(3),app.arguments().value(4));
    else if (test.startsWith("d28_") || test.startsWith("wire16_") || test=="wire32_dual") ok=wireFormatCase(test=="wire32_dual"?4:2,test.endsWith("_dual"),test.startsWith("d28_"));
    else if (test == QStringLiteral("phase_guard")) ok = ChipDiagnosticsTestAccess::phaseGuard();
    else if (test == QStringLiteral("spike_retention_tdm")) ok = ChipDiagnosticsTestAccess::spikeRetentionTdm(app.arguments().value(2));
    else if (test == QStringLiteral("spike_selection")) ok = ChipDiagnosticsTestAccess::spikeSelection(app.arguments().value(2));
    else if (test == QStringLiteral("measured") || test == QStringLiteral("measured_view"))
        ok = ChipDiagnosticsTestAccess::measured(app.arguments().value(2), app.arguments().value(3), test == QStringLiteral("measured"));
    else if (test == QStringLiteral("capture")) ok = ChipDiagnosticsTestAccess::acquisition();
    else if (test == QStringLiteral("stress")) ok = ChipDiagnosticsTestAccess::acquisition(true);
    else if (test == QStringLiteral("independent_stream")) ok = ChipDiagnosticsTestAccess::acquisition(false, true);
    else if (test == QStringLiteral("evidence")) ok = evidenceCase(app.arguments().value(2));
    else if (test == QStringLiteral("lifecycle")) ok = lifecycleCase();
    else if (test == QStringLiteral("workflow")) ok = ChipDiagnosticsTestAccess::verificationUi(false);
    else if (test == QStringLiteral("close_restore")) ok = ChipDiagnosticsTestAccess::verificationUi(true);
    else if (test == QStringLiteral("preflight_readonly")) ok = ChipDiagnosticsTestAccess::verificationUi(false, true);
    else if (test.startsWith(QStringLiteral("probe_"))) ok = spikeProbeCase(test);
    else if (QStringList{"independent", "independent_4100", "broadcast", "local_alias", "block_alias", "cancel_restore", "disconnect_restore", "restore_failure"}.contains(test)) ok = independentCase(test);
    if (ok) std::cout << "PASS " << test.toStdString() << '\n';
    return ok ? 0 : 1;
}
