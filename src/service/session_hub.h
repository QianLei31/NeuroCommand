#pragma once

#include <QByteArray>
#include <QMutex>
#include <QObject>
#include <QJsonObject>
#include <QString>
#include <QVector>

#include <atomic>
#include <memory>

#include "core/channel_routing.h"
#include "core/frame_timestamp_reconciler.h"
#include "core/threadsafe_queue.h"
#include "network/timestamp_checker.h"
#include "io/session_manifest.h"

namespace ccv2 {

class RecordingWorker;
class ReplayController;
class SessionDistributor;
class SocketReceiver2;
class TdmContext;
class TdmPhaseSession;

class SessionHub : public QObject {
    Q_OBJECT
public:
    enum class State {
        Idle,
        ConnectingLive,
        Live,
        ReplayReady,
        ReplayPlaying,
        ReplayPaused,
        Stopping,
        Error,
    };
    Q_ENUM(State)

    struct Statistics {
        qint64 receivedBytes{0};
        qint64 distributedFrames{0};
        qint64 ingressDroppedFrames{0};
        qint64 subscriberDroppedFrames{0};
        qint64 recordedBytes{0};
        qint64 upstreamMissingFrames{0};
    };

    explicit SessionHub(QObject *parent = nullptr);
    ~SessionHub() override;

    void addSubscriber(const std::shared_ptr<ThreadSafeQueue<QByteArray>> &queue);
    qint64 addSubscriberWithFrameOrigin(
        const std::shared_ptr<ThreadSafeQueue<QByteArray>> &queue);
    void removeSubscriber(const std::shared_ptr<ThreadSafeQueue<QByteArray>> &queue);

    bool start(const QString &host,
               int controlPort,
               int dataPort,
               const QString &cmd = QStringLiteral("ctre"),
               double sampleRate = 20000.0);
    bool setLiveWordBytes(int n, bool tagged=false) {
        if ((n != 2 && n != 4) || isRunning() || isRecording() || state()==State::Stopping) return false;
        if(tagged && n!=2)return false;
        m_liveTagged=tagged; m_liveWordBytes = n; return true;
    }
    bool liveTagged() const {return m_liveTagged;}
    bool activeTagged() const {return m_activeTagged;}
    int liveWordBytes() const { return m_liveWordBytes; }
    int activeWordBytes() const { return m_activeWordBytes; }
    void setPhaseEvidenceRoot(const QString &path){m_phaseRoot=path;}
    QJsonObject phaseEvidenceStatus() const { return m_phaseStatus; } // GUI thread
    bool startReplay(const QString &binFile, double fallbackSampleRate);
    bool usingReplaySettings() const { return m_replaySettings; }
    void discardPendingTrigger();
    void stop();
    void stopAsync();
    bool applyVerifiedTdmMode(bool enabled);
    QString liveCommand() const { return m_command; }

    State state() const {
        return static_cast<State>(m_state.load());
    }
    bool isRunning() const;
    bool isConnected() const { return m_connected.load(); }
    bool isReplaying() const;
    double sampleRate() const { return m_sampleRate.load(); }

    void replayTogglePlay();
    void replayPause();
    void replayJumpStart();
    void replayJumpEnd();
    qint64 replayTriggerIndex() const;
    QVector<SessionGap> replayGaps() const;
    void replayJumpToTrigger();
    void replaySkip(double seconds);
    void replaySeekFraction(double frac);

    bool startRecording(const QString &baseDir,
                        const QString &sessionName,
                        qint64 splitBytes = 0, bool triggered = false);
    void stopRecording();
    void stopRecordingAsync();

    // Threshold-triggered recording: while enabled and not already recording,
    // a crossing of `thresholdV` on `channel` (in the chosen direction) emits
    // triggerFired(), which the main window turns into a recording start.
    struct TriggerConfig {
        bool enabled = false;
        int channel = 0;
        double thresholdV = 0.9;
        bool risingAbove = true;  // false = falling below
        // -1 evaluates the direct ADC stream; 0..3 are source-relative TDM slots.
        int tdmSlot = -1;
    };
    void setTriggerConfig(const TriggerConfig &cfg);
    static bool triggerFrameMatchesSlot(qint64 absoluteFrame, int slot) {
        return slot == -1 || (slot >= 0 && slot < kTdmPhaseCount && tdmPhaseForFrame(absoluteFrame) == slot);
    }
    bool isRecording() const { return m_recording.load() || m_recordFinalizing.load(); }
    bool recordingFinalizing() const { return m_recordFinalizing.load(); }
    qint64 recordedBytes() const;
    QString recordingPath() const;
    Statistics statistics() const;
    quint64 timelineEpoch() const { return m_timelineEpoch.load(); }
    qint64 currentFrameIndex() const;
    // For consumer threads (sorters): read the epoch without signal latency so
    // stale in-flight chunks can be dropped at commit time. The hub outlives
    // all page threads (closeEvent stops pages first).
    const std::atomic<quint64> *timelineEpochCounter() const { return &m_timelineEpoch; }
    const std::atomic<qint64> *timelineFrameOriginCounter() const {
        return &m_timelineFrameOrigin;
    }

    // Application-wide TDM state (hardware interleave on/off + phase). Seeded
    // from config at startup, snapshotted into session.json on recording and
    // restored from the manifest on replay.
    TdmContext *tdmContext() const { return m_tdmContext; }

    // Global software reference (common-mode removal), applied by the array
    // display sorters. 0=off, 1=common-average (CAR), 2=median.
    enum ReferenceMode { RefOff = 0, RefCommonAverage = 1, RefMedian = 2 };
    void setReferenceMode(int mode) { m_referenceMode.store(mode); }
    int referenceMode() const { return m_referenceMode.load(); }
    const std::atomic<int> *referenceModeCounter() const { return &m_referenceMode; }

signals:
    void stateChanged(ccv2::SessionHub::State state);
    void connectionEvent(const QString &message);
    void controlLinkResult(bool reachable, const QString &message);
    void connectionStateChanged(bool connected);
    void framesDropped(qint64 frames);
    void statisticsChanged();
    void phaseEvidenceChanged(QJsonObject status);
    void phaseRotationSuspected(QJsonObject event);
    void recordingStateChanged(bool recording, const QString &path);
    void recordingFinalizingChanged(bool finalizing);
    void recordingError(const QString &message);
    void triggerFired(quint64 epoch);
    void replacingSource();
    void persistentWarning(const QString &message);
    void replayFinished();
    void replayError(const QString &message);
    void replayPosition(qint64 curFrame, qint64 totalFrames);
    void replayPlayingChanged(bool playing);
    void replayBackpressureChanged(bool active);
    void timelineReset(quint64 epoch, qint64 targetFrame);

private:
    friend class SessionDistributor;

    bool dispatchNext(const std::shared_ptr<ThreadSafeQueue<QByteArray>> &queue);
    void onChunkLocked(const QByteArray &chunk, qint64 droppedBytesBefore, const StreamBlockInfo &sourceInfo);
    void checkTrigger(const QByteArray &chunk, const StreamBlockInfo &info);
    void clearTriggerBufferLocked();
    SessionIntegrity recordingIntegrityLocked() const;
    void setState(State state);
    void stopInternal(State finalState, const QString &reason);
    void advanceAsyncStop();
    void finishRecordingDrain();
    void resetTimeline(qint64 targetFrame, bool notifyViews = true);
    void performReplaySeek(qint64 targetFrame);
    void cleanupRecordingWorker();
    // Atomically (w.r.t. the distributor's m_dispatchMutex) clears
    // m_recording + m_recordWorker and returns the detached worker, so the
    // caller can stop/delete it without racing onChunkLocked().
    RecordingWorker *detachRecordingWorker(bool *wasRecording);

    std::shared_ptr<ThreadSafeQueue<QByteArray>> m_hubQueue;
    std::unique_ptr<std::atomic_bool> m_stopFlag;
    std::atomic_bool m_distributorStop{false};
    TdmContext *m_tdmContext{nullptr};
    SocketReceiver2 *m_receiver{nullptr};
    ReplayController *m_replay{nullptr};
    SessionDistributor *m_distributor{nullptr};
    RecordingWorker *m_recordWorker{nullptr};
    RecordingWorker *m_finishingWorker{nullptr};
    bool m_drainWasRecording{false};
    bool m_asyncStopping{false};
    std::atomic_bool m_recordFinalizing{false};

    mutable QMutex m_subMutex;
    mutable QMutex m_dispatchMutex;
    QVector<std::shared_ptr<ThreadSafeQueue<QByteArray>>> m_subscribers;

    void beginPhaseSession();
    void endPhaseSession(bool complete);
    QString m_phaseRoot;
    QJsonObject m_phaseStatus;
    TdmPhaseSession *m_phaseSession=nullptr; // guarded by m_dispatchMutex
    quint64 m_phaseGeneration=0;
    bool m_phaseMode=false;
    bool m_liveTagged=false,m_activeTagged=false;
    int m_liveWordBytes = 4, m_activeWordBytes = 4;
    std::atomic<int> m_state{static_cast<int>(State::Idle)};
    std::atomic<int> m_referenceMode{0};
    std::atomic_bool m_connected{false};
    std::atomic_bool m_recording{false};
    std::atomic<double> m_sampleRate{20000.0};
    std::atomic<quint64> m_timelineEpoch{0};
    std::atomic<qint64> m_timelineFrameOrigin{0};
    std::atomic<qint64> m_currentFrameIndex{0};
    std::atomic<qint64> m_receivedBytes{0};
    std::atomic<qint64> m_distributedFrames{0};
    std::atomic<qint64> m_ingressDroppedFrames{0};
    std::atomic<qint64> m_subscriberDroppedFrames{0};
    std::atomic<qint64> m_lastRecordedBytes{0};

    bool m_replaySettings=false, m_savedTdm=false, m_savedPair02=true;
    double m_savedRate=20000.0;
    // Trigger configuration and buffered blocks share the dispatch lock.
    struct PendingBlock { QByteArray bytes; StreamBlockInfo info; };
    QVector<PendingBlock> m_triggerBlocks; // protected by m_dispatchMutex
    qint64 m_triggerFrame=-1, m_triggerBytes=0, m_triggerFileIndex=-1;
    bool m_triggerOverflow=false;
    SessionIntegrity m_triggerBase;
    qint64 m_triggerIngressBase=0;
    TriggerConfig m_trigger;
    double m_triggerPrevValue{0.0};   // distributor-thread only
    bool m_triggerPrimed{false};      // distributor-thread only
    FrameTimestampReconciler m_sourceTimeline;
    TimestampContinuityAnalyzer m_integrityAnalyzer;
    SessionIntegrity m_integrity;
    bool m_timestampCounterObserved{false};
    SessionIntegrity m_recordingIntegrityBase;
    qint64 m_recordingIngressBase{0};
    std::atomic<qint64> m_upstreamMissingFrames{0};

    QString m_sourceType{QStringLiteral("live")};
    QString m_host;
    int m_controlPort{0};
    int m_dataPort{0};
    QString m_command{QStringLiteral("ctre")};
    QString m_recordingPath;
};

}  // namespace ccv2
