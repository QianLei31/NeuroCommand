#include "signal/dummy_noise_source.h"
#include "signal/sndr_calculator.h"
#include "service/dummy_stream_server.h"
#include "ui/widgets/settings_panel.h"
#include "theme/theme_manager.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QTcpSocket>
#include <QTcpServer>
#include <QThread>
#include <QFontDatabase>
#include <QFile>
#include <QtEndian>
#include <cmath>
#include <iostream>

using namespace ccv2;
constexpr double fs = 20000, lsb = 1.8 / 4096.0;
bool require(bool ok, const char *message) {
    if (!ok) std::cerr << "FAIL " << message << '\n';
    return ok;
}
double bandRms(const QVector<double> &v, double low = 1000, double high = 5000) {
    constexpr int n = 4096;
    double sum = 0; int windows = 0;
    for (int begin = 0; begin + n <= v.size(); begin += n) {
        const auto psd = noisePowerSpectrum(v.mid(begin, n), fs);
        for (int k = 0; k < psd.size(); ++k) if (k * fs / n >= low && k * fs / n <= high) sum += psd[k] * fs / n;
        ++windows;
    }
    return windows ? std::sqrt(sum / windows) : 0;
}
template<class Predicate> bool waitFor(Predicate predicate, int ms) {
    QElapsedTimer timer; timer.start();
    while (!predicate() && timer.elapsed() < ms) { QCoreApplication::processEvents(QEventLoop::AllEvents, 10); QThread::msleep(1); }
    return predicate();
}

bool levels() {
    for (double target : {5.0, 10.0, 20.0}) {
        DummyNoiseSource source;
        if (!require(source.configure(2, fs, 1000, 5000, target), "valid noise configuration")) return false;
        QVector<double> a, b;
        for (int i = 0; i < 65536; ++i) { a << source.nextInputUv(0); b << source.nextInputUv(1); }
        const double analog = bandRms(a);
        std::cout << "target=" << target << " analog=" << analog;
        if (!require(std::abs(analog / target - 1) < 0.035, "analog 1-5kHz RMS matches target")) return false;
        const double low = bandRms(a, 0, 500), high = bandRms(a, 7500, 10000);
        if (!require((low * low + high * high) / (analog * analog) < 0.01, "noise has expected band-limited shape")) return false;
        double cross = 0, aa = 0, bb = 0;
        for (int i = 0; i < a.size(); ++i) { cross += a[i] * b[i]; aa += a[i] * a[i]; bb += b[i] * b[i]; }
        if (!require(std::abs(cross / std::sqrt(aa * bb)) < 0.04, "channels are not copies of one noise waveform")) return false;
        for (double gain : {60.0, 180.0}) {
            QVector<double> quantized;
            for (double uv : a) {
                const int code = qBound(0, qRound((0.9 + uv * gain * 1e-6) / lsb), 4095);
                if (!require(code > 0 && code < 4095, "preset noise does not clip")) return false;
                quantized << code * lsb / gain * 1e6;
            }
            const double measured = bandRms(quantized);
            std::cout << " ADC@" << gain << "x=" << measured;
            if (!require(std::abs(measured / target - 1) < 0.08, "12-bit measured RMS is within declared quantization/statistical tolerance")) return false;
        }
        std::cout << '\n';
    }
    return true;
}

bool continuity() {
    DummyNoiseSource source;
    if (!source.configure(2, fs, 1000, 5000, 10)) return false;
    QVector<double> first;
    for (int i = 0; i < 4096; ++i) { first << source.nextInputUv(0); source.nextInputUv(1); }
    source.reset();
    int index = 0;
    for (int batch : {160, 17, 900, 3019}) for (int i = 0; i < batch; ++i, ++index) {
        if (!require(source.nextInputUv(0) == first[index], "batch boundaries do not reset filter or RNG")) return false;
        source.nextInputUv(1);
    }
    bool different = false;
    for (int i = 0; i < 4096; ++i) { different = different || source.nextInputUv(0) != first[i]; source.nextInputUv(1); }
    if (!require(different, "noise is not a repeated lookup table")) return false;
    return require(!source.configure(2, 5000, 1000, 5000, 10), "reject a band above Nyquist") &&
           require(!source.configure(2, fs, 1000, 5000, -5), "reject negative RMS");
}

bool network() {
    QTcpServer reserve; reserve.listen(QHostAddress::LocalHost, 0); const int port = reserve.serverPort(); reserve.close();
    DummyStreamServer server; server.setWaveform(DummyWaveform::Noise);
    if (!require(server.configureNoise(10, 180) && server.start(port, port), "noise TCP server starts")) return false;
    if (!require(!server.configureNoise(5, 60), "cannot silently change units in a running stream")) return false;
    QTcpSocket socket; QByteArray bytes;
    QObject::connect(&socket, &QTcpSocket::connected, &socket, [&]() { socket.write("ctre"); });
    QObject::connect(&socket, &QTcpSocket::readyRead, &socket, [&]() { bytes += socket.readAll(); });
    socket.connectToHost(QHostAddress::LocalHost, port);
    if (!require(waitFor([&]() { return bytes.size() >= 16384 * 1024; }, 6000), "noise streams at useful speed")) return false;
    socket.abort();
    QVector<double> samples;
    for (int f = 0; f < 16384; ++f) {
        for (int ch = 0; ch < 256; ++ch) {
            const quint32 raw = qFromLittleEndian<quint32>(bytes.constData() + f * 1024 + ch * 4);
            if (!require((raw >> 12) == quint32(f), "all noise frames carry continuous timestamps")) return false;
            if (!ch) samples << (raw & 0xfff) * lsb / 180.0 * 1e6;
        }
    }
    const double measured = bandRms(samples);
    std::cout << "network measured=" << measured << " uVrms\n";
    return require(std::abs(measured / 10 - 1) < 0.08, "received ADC data has configured 1-5kHz RMS");
}

bool settings(const QString &preview) {
    SettingsPanel panel;
    ThemeManager theme; theme.apply(QStringLiteral("dark"));
    panel.setManagedTestSource(true); panel.setDummyWaveform(QStringLiteral("noise")); panel.setLocalTestEnabled(true);
    auto *preset = panel.findChild<QComboBox *>(QStringLiteral("dummyNoisePreset"));
    auto *custom = panel.findChild<QDoubleSpinBox *>(QStringLiteral("dummyNoiseRms"));
    if (!require(preset && custom && panel.dummyWaveform() == QStringLiteral("noise"), "noise source available in Settings")) return false;
    preset->setCurrentIndex(0); if (!require(panel.dummyNoiseRmsUv() == 5, "5 uV preset")) return false;
    preset->setCurrentIndex(2); if (!require(panel.dummyNoiseRmsUv() == 20, "20 uV preset")) return false;
    preset->setCurrentIndex(3); custom->setValue(12.5);
    if (!require(panel.dummyNoiseRmsUv() == 12.5, "custom RMS")) return false;
    panel.setDummyNoise(10, 180); panel.setManagedTestSource(true);
    if (!require(panel.dummyWaveform() == QStringLiteral("noise") && panel.dummyNoiseRmsUv() == 10 && panel.dummyNoiseGain() == 180,
                 "restored config preserves noise waveform, level and gain")) return false;
    panel.setRecordingStatus(true, QStringLiteral("录制中"));
    if (!require(!preset->isEnabled() && !custom->isEnabled(), "recording prevents a mid-file noise-level change")) return false;
    panel.setRecordingStatus(false, {});
    if (!require(preset->isEnabled(), "noise settings unlock after recording")) return false;
    if (!preview.isEmpty()) {
        panel.show(); QCoreApplication::processEvents(); panel.grab().save(preview);
        preset->setCurrentIndex(3); custom->setValue(12.5);
        QCoreApplication::processEvents(); panel.grab().save(preview + QStringLiteral(".custom.png"));
        panel.setDummyNoise(10, 180);
    }
    bool applied = false;
    QObject::connect(&panel, &SettingsPanel::localTestToggled, &panel, [&](bool enabled, int, int, bool managed) {
        applied = enabled && managed && panel.dummyWaveform() == QStringLiteral("noise") && panel.dummyNoiseGain() == 180;
    });
    panel.findChild<QPushButton *>(QStringLiteral("settingsSaveButton"))->click();
    return require(applied, "save applies selected noise settings");
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    for (const auto *font : {"C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/consola.ttf"})
        if (QFile::exists(QString::fromLatin1(font))) QFontDatabase::addApplicationFont(QString::fromLatin1(font));
    const QString name = app.arguments().value(1);
    const bool ok = name == "levels" ? levels() : name == "continuity" ? continuity() : name == "network" ? network() : name == "settings" && settings(app.arguments().value(2));
    if (ok) std::cout << "PASS " << name.toStdString() << '\n';
    return ok ? 0 : 1;
}
