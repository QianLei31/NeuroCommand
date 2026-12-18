#pragma once
#include "service/chip_diagnostics.h"

namespace ccv2 {

quint16 independentRecValue(quint16 original, int channel);
bool loadRegisterRecovery(const QString &path, QJsonObject *metadata,
                          QVector<RegisterReadback> *rows, QString *error);

class RegisterVerificationWorker : public QThread {
    Q_OBJECT
public:
    RegisterVerificationWorker(QString host, int port, int replyBytes,
                               QVector<RegisterReadback> original, QString recoveryPath,
                               QString chipId, bool recoveryOnly = false, QObject *parent = nullptr);
    void cancel() { m_cancel.store(true); }
    int commandSpacingMs = 50; // Tests may shorten this only on loopback.
    int timeoutMs = 2500;
    bool verified = false, restorationConfirmed = false, needsRecovery = false;
    QVector<RegisterReadback> restoredRows;
    QJsonObject report;
    QString error;
signals:
    void stageProgress(const QString &stage, int channel, int done, int total, bool restoring);
protected:
    void run() override;
private:
    QString m_host, m_recoveryPath, m_chipId;
    int m_port, m_replyBytes;
    QVector<RegisterReadback> m_original;
    bool m_recoveryOnly;
    std::atomic_bool m_cancel{false};
};
} // namespace ccv2
