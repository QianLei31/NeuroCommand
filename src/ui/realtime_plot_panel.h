#pragma once

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTimer>
#include <QPointer>
#include <QWidget>

#include <atomic>
#include <memory>

#include "config/config_manager.h"
#include "core/channel_address_state.h"
#include "core/network_state.h"
#include "core/threadsafe_queue.h"
#include "network/data_sorter.h"

class QToolButton;

namespace ccv2 {

class StackWaveformView;
class WaveformWidget;
class SessionHub;
class ObservationGroup;

class RealtimePlotPanel : public QWidget {
    Q_OBJECT

public:
    explicit RealtimePlotPanel(ConfigManager *cfgMgr,
                               NetworkState *networkState,
                               ChannelAddressState *channelState,
                               QWidget *parent = nullptr);
    void shutdown();
    void setWaveTheme(const QMap<QString, QString> &palette);
    void setSessionHub(SessionHub *hub);
    void setObservationGroup(ObservationGroup *group);
    void onActivated();
    void onDeactivated();

private slots:
    void startStream();
    void stopStream();
    void pauseStream();
    void resumeStream();
    void refresh();
    void applyChannels();
    void applyViewLength();
    void onNetworkChanged(const QString &host, int port);
    void onGetChannelAddress();

private:
    void selectLocalChannels();
    QVector<int> observationSlots(int adc,bool pair02) const;
    bool usingSharedGroup() const;
    int m_focusRelative=-1;
    bool m_focusIsTdm=false;
    bool m_appliedTdm=false, m_appliedPair02=true;
    bool m_hasPreviewSlot=true; // A transient focus never displaces a pinned output.
    ObservationGroup *m_observationGroup=nullptr;
    QComboBox *m_observationSource=nullptr;
    QVector<int> parseChannels() const;
    void buildUi(const QVector<int> &defaultChannels, bool settingsOpen);
    void updateFooter();
    void setMonitorStatus(const QString &text,const char *state);
    bool applyChannelsInternal(bool retainCommon=false);
    bool applyViewLengthInternal(bool showMessage);
    int refreshIntervalMs() const;
    void updateTimeHint();
    bool stackMode() const;
    int displaySignalMode() const;
    int stackYScaleMode() const;
    void updateStackYScale();
    QVector<int> effectiveChannelsForMode(const QVector<int> &channels) const;
    void updateOriginPlots(const QVector<int> &channels,
                           const QVector<QVector<double>> &samples,
                           const QVector<qint64> &firstSampleIndices,
                           bool tdmMode,
                           bool evenSampleIsFirstLocalEle);
    void updateStackPlots(const QVector<int> &channels,
                          const QVector<QVector<double>> &samples,
                          const QVector<qint64> &firstSampleIndices,
                          bool tdmMode,
                          bool evenSampleIsFirstLocalEle);
    void saveRealtimeConfig() const;
    // Debounced entry point for edit handlers: every control change used to
    // rewrite the whole INI synchronously on the GUI thread.
    void scheduleSaveRealtimeConfig();
    bool stopThreads();
    void resetTimelineState(quint64 epoch, qint64 targetFrame);
    // Mirror the global TdmContext into this page's controls and displays.
    void applyTdmState(bool enabled, bool evenFirst);

    QString m_defaultHost;
    ConfigManager *m_cfgMgr;
    double m_samplingRate{20000.0};
    int m_samplesPerView{1200};
    QString m_defaultChannelsText;
    int m_defaultRefreshHz{10};
    int m_defaultViewMode{1};
    int m_defaultSignalMode{0};
    int m_defaultRefMode{0};
    int m_defaultStackYScaleMode{0};
    NetworkState *m_networkState;
    ChannelAddressState *m_channelState;
    std::shared_ptr<ThreadSafeQueue<QByteArray>> m_rawQueue;
    std::shared_ptr<RealtimeStreamState> m_streamState;

    std::unique_ptr<std::atomic_bool> m_stopFlag;
    QPointer<SessionHub> m_hub;  // hub dies before the page tree on shutdown
    QThread *m_receiver{nullptr};  // unused in V6 (kept for stop machinery)
    DataSorter *m_sorter{nullptr};

    bool m_paused{false};
    bool m_streaming{false};
    bool m_firstRefreshPending{false};
    qint64 m_rxBytes{0};
    qint64 m_parsedFrames{0};
    qint64 m_droppedFrames{0};
    int m_leftoverBytes{0};
    int m_lastBufferSamples{0};

    QLineEdit *m_rtChEdit{nullptr};
    QComboBox *m_viewModeCombo{nullptr};
    QComboBox *m_signalModeCombo{nullptr};
    QComboBox *m_refModeCombo{nullptr};
    QComboBox *m_stackYScaleCombo{nullptr};
    QCheckBox *m_tdmCheckbox{nullptr};
    QComboBox *m_tdmPhaseCombo{nullptr};
    QSpinBox *m_rtPointsSpin{nullptr};
    QSpinBox *m_refreshHzSpin{nullptr};
    QToolButton *m_settingsButton{nullptr};
    QLabel *m_sourceTitle{nullptr}, *m_laneCount{nullptr};
    QLabel *m_frameLabel{nullptr}, *m_lossLabel{nullptr};
    QColor m_plotBackground{QStringLiteral("#15191a")};
    QLabel *m_rtTimeHint{nullptr};
    QLabel *m_rtStatus{nullptr};
    QPushButton *m_btnGetAddrRt{nullptr};
    QPushButton *m_btnApplyAxis{nullptr};

    QPushButton *m_btnApply{nullptr};

    QVector<WaveformWidget *> m_waveWidgets;
    QStackedWidget *m_plotModeStack{nullptr};
    StackWaveformView *m_stackLeftView{nullptr};
    StackWaveformView *m_stackRightView{nullptr};
    QTimer m_refreshTimer;
    QTimer m_saveDebounceTimer;
};

}  // namespace ccv2
