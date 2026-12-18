#pragma once
#include <QWidget>
#include <QFutureWatcher>
#include <QTimer>
#include <functional>
#include <array>
#include "service/chip_diagnostics.h"
#include "signal/spike_probe.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QToolButton;
class QListWidget;
class QTabWidget;
class QDialog;
class QFrame;
class QVBoxLayout;

namespace ccv2 {
class ConfigManager;
class NetworkState;
class SessionHub;
class WaveformWidget;
class ChipStatusMap;
class RegisterVerificationWorker;
struct ThemePalette;

class ChipDiagnosticsPanel : public QWidget {
    Q_OBJECT
public:
    ChipDiagnosticsPanel(ConfigManager *config, NetworkState *network, SessionHub *hub,
                         QWidget *parent = nullptr);
    ~ChipDiagnosticsPanel() override;
    bool isBusy() const { return m_busy; }
    int spiReplyBytes() const;
    bool blocksHardwareOperations() const { return m_busy || m_recoveryBlocked; }
    bool requestClose();
    void shutdown();
    void invalidateSnapshot(const QString &reason, bool affectsNoise = false);
    void setTheme(const ThemePalette &palette);
    void setStartGuard(std::function<QString()> guard) { m_startGuard = std::move(guard); }
    void setSimulationProvider(std::function<bool()> fn) { m_simulationProvider = std::move(fn); }
signals:
    void busyChanged(bool busy);
    void controlLinkResult(bool ok, const QString &message);
    void closeReady();
private:
    friend class ChipDiagnosticsTestAccess;
    void buildUi();
    void saveOptions();
    void startScan(bool verifyRec);
    void startPreflight();
    void startVerification(bool recoveryOnly = false);
    void refreshRecoveryState();
    void startNoise();
    void importNoiseFile(const QString &path);
    void rescaleNoise();
    void reintegrateNoise();
    void renderSpectrum();
    void cancel();
    void setBusy(bool busy);
    bool canStart();
    NoiseDiagnosticOptions options() const;
    void rebuildResults();
    void selectLane(int lane);
    void updateOverview();
    void updateParamSummary();
    void setStepState(int step, const QString &badge, const char *state);
    void scheduleProbe();
    void launchProbe();
    void renderProbe();
    void exportReport();
    void exportReportTo(const QString &path);
    void saveBaseline();
    void loadBaseline();
    QJsonObject report(bool includeNoise = true) const;
    QString registerStatus(int adc) const;
    int registerSeverity(int adc) const;
    ConfigManager *m_config;
    NetworkState *m_network;
    SessionHub *m_hub;
    std::function<QString()> m_startGuard;
    std::function<bool()> m_simulationProvider;
    bool m_busy = false, m_shuttingDown = false, m_scanComplete = false, m_stale = true;
    bool m_ownedSession = false, m_simulated = false;
    bool m_verifyAfterScan = false;
    bool m_noiseStale = false, m_noiseSimulated = false;
    bool m_noiseAcquiring = false;
    QString m_noiseEndpoint, m_noiseChipId, m_spiError, m_noiseError;
    int m_scanPasses = 0;
    int m_scanReplyBytes = 0;
    QString m_snapshotChipId, m_streamCommand;
    QString m_endpoint, m_scanTime, m_noiseTime, m_resultError, m_staleReason;
    QVector<RegisterReadback> m_registers;
    QVector<NoiseDiagnosticRow> m_noise;
    NoiseDiagnosticOptions m_noiseOptions;
    qint64 m_frames = 0, m_gaps = 0, m_tsErrors = 0;
    qint64 m_ingressDroppedFrames = 0;
    bool m_noiseComplete = false;
    QJsonObject m_baseline;
    QJsonObject m_verification;
    QString m_recoveryPath;
    bool m_recoveryBlocked = false, m_closeAfterRestore = false;
    RegisterVerificationWorker *m_verifier = nullptr;
    int m_protocolDelayMs = 50; // Production timing; only the friend test harness changes it.
    QPushButton *m_recover = nullptr;
    QLabel *m_verificationLabel = nullptr;
    RegisterScanWorker *m_scanWorker = nullptr;
    NoiseDiagnosticWorker *m_noiseWorker = nullptr;
    std::shared_ptr<ThreadSafeQueue<QByteArray>> m_queue;
    QFutureWatcher<QString> m_exportWatcher;
    QFutureWatcher<MeasuredNoiseFileResult> m_importWatcher;
    std::shared_ptr<std::atomic_bool> m_importCancel;
    QJsonObject m_noiseProvenance;
    QFutureWatcher<SpikeProbeResult> m_probeWatcher;
    QTimer m_probeTimer;
    SpikeProbeResult m_probeResult;
    quint64 m_probeRevision = 0, m_runningProbeRevision = 0;
    bool m_probePending = false;
    int m_selectedLane = 0, m_probeResultLane = -1;
    QTimer m_saveTimer;
    QWidget *m_optionsBox = nullptr;
    QWidget *m_captureOptions = nullptr;
    QDoubleSpinBox *m_filterHp = nullptr, *m_filterLp = nullptr;
    QComboBox *m_filterOrder = nullptr, *m_filterNotch = nullptr;
    QComboBox *m_profile = nullptr, *m_passes = nullptr, *m_streamProfile = nullptr, *m_fft = nullptr;
    QDoubleSpinBox *m_fs = nullptr, *m_duration = nullptr, *m_low = nullptr, *m_high = nullptr;
    QDoubleSpinBox *m_gain = nullptr, *m_limit = nullptr;
    QCheckBox *m_tdm = nullptr, *m_timestamp = nullptr, *m_quiet = nullptr;
    QLineEdit *m_chipId = nullptr;
    QComboBox *m_mapMode = nullptr;
    QLabel *m_mapLegend = nullptr;
    QLabel *m_status = nullptr, *m_summary = nullptr, *m_detail = nullptr, *m_networkLabel = nullptr;
    QProgressBar *m_progress = nullptr;
    QPushButton *m_start = nullptr, *m_scan = nullptr, *m_capture = nullptr, *m_cancel = nullptr;
    QPushButton *m_export = nullptr, *m_saveBaseline = nullptr, *m_loadBaseline = nullptr;
    QPushButton *m_importNoise = nullptr;
    std::array<QLabel *, 4> m_kpiValues{}, m_kpiNotes{};
    // Three-step overview: SPI configuration, background noise, software spike check.
    std::array<QFrame *, 3> m_stepCards{};
    std::array<QVBoxLayout *, 3> m_stepLayouts{};
    std::array<QLabel *, 3> m_stepNumbers{}, m_stepBadges{};
    QLabel *m_simBadge = nullptr, *m_attentionCount = nullptr, *m_emptyHint = nullptr;
    QToolButton *m_probeInfo = nullptr;
    int m_countMeasured = 0, m_countWarn = 0, m_countInvalid = 0;
    QColor m_textColor;
    QLabel *m_qualityLabel = nullptr, *m_probeMessage = nullptr, *m_probeMetrics = nullptr, *m_laneIdentity = nullptr;
    QListWidget *m_anomalies = nullptr;
    QSpinBox *m_laneSelect = nullptr;
    QPushButton *m_optionsToggle = nullptr;
    QDialog *m_optionsDialog = nullptr;
    QCheckBox *m_probeEnabled = nullptr;
    QCheckBox *m_showProbeTemplate = nullptr;
    QDoubleSpinBox *m_probeAmplitude = nullptr, *m_probeWidth = nullptr, *m_probeRate = nullptr, *m_probeSigma = nullptr;
    QDoubleSpinBox *m_probeRefractory = nullptr;
    QComboBox *m_probeView = nullptr, *m_probeWindow = nullptr;
    QComboBox *m_backgroundMode = nullptr;
    QLabel *m_backgroundInfo = nullptr;
    QTabWidget *m_charts = nullptr;
    ChipStatusMap *m_map = nullptr;
    WaveformWidget *m_distribution = nullptr, *m_histogram = nullptr, *m_timePlot = nullptr, *m_psdPlot = nullptr;
    WaveformWidget *m_probePlot = nullptr;
    QColor m_probeColor, m_mutedCurveColor;
    QColor m_injectionColor;
    QColor m_curveColor, m_okColor, m_warnColor, m_errorColor;
};
} // namespace ccv2
