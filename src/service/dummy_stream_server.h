#pragma once

#include <QObject>
#include <QSet>
#include <QVector>

#include <random>
#include "signal/dummy_noise_source.h"

class QCoreApplication;
class QTcpServer;
class QTcpSocket;
class QTimer;

namespace ccv2 {

enum class DummyWaveform { Sine, Spike, Noise };

class DummyStreamServer : public QObject {
    Q_OBJECT

public:
    static constexpr int kChannels = 256;
    static constexpr int kSampleRate = 20000;
    static constexpr double kBaseFrequencyHz = 177.0;
    static constexpr double kFrequencyStepHz = 0.5;

    explicit DummyStreamServer(QObject *parent = nullptr);
    ~DummyStreamServer() override;
    bool start(int controlPort, int dataPort, QString *error = nullptr);

    void setWireWordBytes(int n,bool tagged=false) { m_wordBytes=n==2?2:4; m_tagged=n==2&&tagged; }
    void setWaveform(DummyWaveform waveform) { m_waveform = waveform; }
    DummyWaveform waveform() const { return m_waveform; }
    bool configureNoise(double inputRmsUv, double gain, QString *error = nullptr);
    double noiseRmsUv() const { return m_noiseRmsUv; }
    double noiseGain() const { return m_noiseGain; }

signals:
    void serverError(const QString &message);

private:
    void acceptSinglePortClients();
    void acceptControlClients();
    void acceptDataClients();
    void removeClient(QTcpSocket *socket);
    void resetPhases();
    void sendBatch();
    void receiveCommand(QTcpSocket *socket, bool singlePort);
    QByteArray simulatedSpiReply(quint32 command);

    QTcpServer *m_controlServer{nullptr};
    QTcpServer *m_dataServer{nullptr};
    QTimer *m_streamTimer{nullptr};
    QSet<QTcpSocket *> m_controlClients;
    QSet<QTcpSocket *> m_streamClients;
    QVector<double> m_sinState;
    QVector<double> m_cosState;
    QVector<double> m_sinStep;
    QVector<double> m_cosStep;
    int m_wordBytes = 4; bool m_tagged=false;
    DummyWaveform m_waveform{DummyWaveform::Sine};
    DummyNoiseSource m_noise;
    double m_noiseRmsUv = 10, m_noiseGain = 60;
    QVector<int> m_spikeCountdown;   // samples remaining in current spike, per channel
    QVector<double> m_spikeRateHz;   // fixed firing-rate profile; zero means silent
    QVector<double> m_spikePeakCounts;  // fixed input-referred amplitude after gain
    quint32 m_timestamp{0};
    std::mt19937 m_rng{0xC0FFEEu};
    bool m_singlePort{true};
    bool m_dualPortArmed{false};
    quint32 m_spiReadPipeline{0};
    QVector<quint16> m_simulatedRec = QVector<quint16>(256, 0x860);
    QVector<quint16> m_simulatedDac = QVector<quint16>(256, 0x8000);
};

int runDummyServerMode(QCoreApplication &app, const QStringList &arguments);

}  // namespace ccv2
