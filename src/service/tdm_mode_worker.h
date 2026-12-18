#pragma once

#include <QThread>
#include <QString>
#include <QVector>
#include <atomic>

namespace ccv2 {

constexpr quint32 kElecShiftOn = 27u << 26;
constexpr quint32 kElecShiftOff = 28u << 26;

struct TdmModeResult {
    bool confirmed{false};
    bool writeAttempted{false};
    bool spiValidated{false};
    QVector<quint16> muxSamples;
    QString error;
};

class TdmModeWorker final : public QThread {
public:
    TdmModeWorker(QString host,int port,int replyBytes,bool enable,QObject *parent=nullptr);
    void cancel() { m_cancel.store(true); }
    TdmModeResult result() const { return m_result; } // Read after finished.
protected:
    void run() override;
private:
    QString m_host;
    int m_port,m_replyBytes;
    bool m_enable;
    std::atomic_bool m_cancel{false};
    TdmModeResult m_result;
};

} // namespace ccv2
