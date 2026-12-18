#pragma once
#include "core/threadsafe_queue.h"
#include "io/session_manifest.h"
#include <QThread>
#include <QJsonObject>
#include <atomic>

namespace ccv2 {
// One live software-TDM interval. Transport and display never wait for votes.
class TdmPhaseSession : public QThread {
    Q_OBJECT
public:
    TdmPhaseSession(QString root,SessionMetadata meta,quint64 epoch,quint64 generation);
    void enqueue(const QByteArray &bytes,const StreamBlockInfo &info,qint64 dropped);
    void finish(bool complete);
signals:
    void updateReady(quint64 generation,QJsonObject result);
    void failed(quint64 generation,QString error);
protected:
    void run() override;
private:
    struct Batch {QByteArray bytes;StreamBlockInfo info;qint64 dropped=0;};
    QString m_root;
    SessionMetadata m_meta;
    quint64 m_epoch,m_generation;
    ThreadSafeQueue<Batch> m_queue{256};
    std::atomic_bool m_stop{false},m_incomplete{false};
};
}
