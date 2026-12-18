#include "ui/chip_diagnostics_panel.h"
#include "core/constants.h"
#include "signal/sndr_calculator.h"
#include "config/config_manager.h"
#include "core/network_state.h"
#include "core/tdm_context.h"
#include "service/session_hub.h"
#include "service/register_verification.h"
#include <QDir>
#include <QDialog>
#include <QFileInfo>
#include "theme/theme_manager.h"
#include "ui/waveform_widget.h"
#include "ui/activity_ramp.h"
#include "ui/compact_spin_box.h"
#include "ui/observation_controls.h"
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QLinearGradient>
#include <QMenu>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFile>
#include <QFrame>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSplitter>
#include <QStyle>
#include <QSpinBox>
#include <QToolButton>
#include <QListWidget>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrent>
#include <algorithm>
#include <cmath>
#include <limits>

namespace ccv2 {
namespace {
// A caption that prefers its full text but may shrink to nothing when space runs out,
// so the number beside it never clips.
class YieldingLabel : public QLabel {
public:
    using QLabel::QLabel;
    QSize minimumSizeHint() const override { return {0, QLabel::minimumSizeHint().height()}; }
};
QString hexWord(quint16 value, int width = 4) {
    return QStringLiteral("0x%1").arg(value, width, 16, QLatin1Char('0')).toUpper();
}
QString endpoint(NetworkState *network) {
    return QStringLiteral("%1:%2 / %3").arg(network->host()).arg(network->port()).arg(network->dataPort());
}
}

class ChipStatusMap : public QWidget {
public:
    explicit ChipStatusMap(QWidget *parent = nullptr) : QWidget(parent) {
        setMinimumSize(190, 190 + kLegendHeight); setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        severity.fill(0, 256);
        metric.fill(std::numeric_limits<double>::quiet_NaN(), 256);
        setMouseTracking(true);
    }
    QVector<int> severity;
    QVector<double> metric;
    bool noiseMode = false;
    double metricMax = 1;
    QColor ok{75, 185, 140}, warn{215, 170, 55}, bad{220, 85, 85};
    QColor text{200, 205, 210}, muted{140, 146, 156}, empty{40, 44, 50};
    int selected = -1;
    std::function<void(int)> clicked;
protected:
    static constexpr int kLegendHeight = 34;
    QRectF grid() const {
        const double side = qMax(16, qMin(width() - 4, height() - 4 - kLegendHeight));
        return QRectF((width() - side) / 2, 2, side, side);
    }
    static int adcAt(int col, int row) {
        const int block = col * 4 + (col % 2 ? 3 - row / 4 : row / 4);
        return block * 4 + row % 4;
    }
    static QString compact(double value) {
        return value >= 1000 ? QString::number(value / 1000, 'g', 3) + QStringLiteral(" k") : QString::number(value, 'g', 3);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this); p.setRenderHint(QPainter::Antialiasing);
        const QRectF g = grid(); const double s = g.width() / 16;
        const double gap = s >= 12 ? 2 : 1;
        for (int row = 0; row < 16; ++row) for (int col = 0; col < 16; ++col) {
            const int adc = adcAt(col, row), state = severity.value(adc);
            QColor color = state == 1 ? ok : state == 2 ? warn : state == 3 ? bad : empty;
            if (noiseMode) {
                color = empty;
                if (std::isfinite(metric[adc]) && state < 3) color = activityRampColor(metric[adc] / metricMax);
            }
            const QRectF cell(g.x() + col * s + gap / 2, g.y() + row * s + gap / 2, s - gap, s - gap);
            p.setPen(Qt::NoPen); p.setBrush(color);
            p.drawRoundedRect(cell, 2, 2);
            if (noiseMode && state == 3) {
                // Invalid lanes are hatched, never coloured as if they were quiet.
                p.save(); p.setClipRect(cell); p.setPen(QPen(bad, 1.2));
                for (double d = -cell.height(); d < cell.width(); d += 3.5)
                    p.drawLine(QPointF(cell.left() + d, cell.bottom()), QPointF(cell.left() + d + cell.height(), cell.top()));
                p.restore();
                p.setPen(QPen(bad, 1)); p.setBrush(Qt::NoBrush); p.drawRoundedRect(cell.adjusted(0.5, 0.5, -0.5, -0.5), 2, 2);
            }
            if (adc == selected) {
                p.setPen(QPen(text, 2)); p.setBrush(Qt::NoBrush);
                p.drawRoundedRect(cell.adjusted(-1, -1, 1, 1), 3, 3);
            }
        }
        // Legend belongs to the map so its colours can never drift from the cells.
        QFont small = font(); small.setPixelSize(11); p.setFont(small);
        const double y = g.bottom() + 8;
        if (noiseMode) {
            const QRectF bar(g.left(), y, g.width(), 8);
            QLinearGradient ramp(bar.topLeft(), bar.topRight());
            for (double t : {0.0, 0.25, 0.5, 0.75, 1.0}) ramp.setColorAt(t, activityRampColor(t));
            p.setPen(Qt::NoPen); p.setBrush(ramp); p.drawRoundedRect(bar, 2, 2);
            p.setPen(muted);
            const QRectF labels(g.left(), bar.bottom() + 2, g.width(), 14);
            p.drawText(labels, Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("0"));
            p.drawText(labels, Qt::AlignHCenter | Qt::AlignVCenter, compact(metricMax / 2));
            p.drawText(labels, Qt::AlignRight | Qt::AlignVCenter, compact(metricMax) + QStringLiteral(" µVrms"));
        } else {
            double x = g.left();
            const QList<QPair<QColor, QString>> keys{{ok, QStringLiteral("正常")}, {warn, QStringLiteral("待核实")},
                                                     {bad, QStringLiteral("无效")}, {empty, QStringLiteral("未测量")}};
            for (const auto &key : keys) {
                p.setPen(Qt::NoPen); p.setBrush(key.first); p.drawRoundedRect(QRectF(x, y + 3, 10, 10), 2, 2);
                p.setPen(muted); const int w = p.fontMetrics().horizontalAdvance(key.second);
                p.drawText(QRectF(x + 14, y, w + 2, 16), Qt::AlignLeft | Qt::AlignVCenter, key.second);
                x += 14 + w + 12;
            }
        }
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        const QRectF g = grid(); if (!g.contains(event->position())) return;
        const int col = qBound(0, int((event->position().x() - g.x()) * 16 / g.width()), 15);
        const int row = qBound(0, int((event->position().y() - g.y()) * 16 / g.height()), 15);
        const int adc = adcAt(col, row);
        setToolTip(QStringLiteral("ADC %1 · Block %2 · Local %3\n带内输出 %4")
            .arg(adc).arg(adc / 4).arg(adc % 4).arg(std::isfinite(metric[adc]) ? QString::number(metric[adc], 'g', 4) + QStringLiteral(" µVrms") : QStringLiteral("未测量")));
    }
    void mousePressEvent(QMouseEvent *event) override {
        const QRectF g = grid();
        if (event->button() != Qt::LeftButton || !g.contains(event->position())) return;
        const int col = qBound(0, int((event->position().x() - g.x()) * 16 / g.width()), 15);
        const int row = qBound(0, int((event->position().y() - g.y()) * 16 / g.height()), 15);
        selected = adcAt(col, row); update(); if (clicked) clicked(selected);
    }
};

ChipDiagnosticsPanel::ChipDiagnosticsPanel(ConfigManager *config, NetworkState *network,
        SessionHub *hub, QWidget *parent) : QWidget(parent), m_config(config), m_network(network), m_hub(hub) {
    setObjectName(QStringLiteral("chipDiagnosticsPage"));
    buildUi();
    m_recoveryPath = QDir(QFileInfo(m_config->path()).absolutePath()).filePath(QStringLiteral("chip_checks/pending_rec_recovery.json"));
    refreshRecoveryState();
    QTimer::singleShot(0, this, [this]() { setBusy(m_busy); });
    m_saveTimer.setSingleShot(true); m_saveTimer.setInterval(500);
    m_probeTimer.setSingleShot(true); m_probeTimer.setInterval(120);
    connect(&m_probeTimer, &QTimer::timeout, this, &ChipDiagnosticsPanel::launchProbe);
    connect(&m_probeWatcher, &QFutureWatcher<SpikeProbeResult>::finished, this, [this]() {
        if (m_shuttingDown) return;
        if (m_runningProbeRevision == m_probeRevision && !m_noiseAcquiring) {
            m_probeResult = m_probeWatcher.result(); m_probeResultLane = m_selectedLane;
            renderProbe(); updateOverview();
        }
        if (m_probePending) { m_probePending = false; m_probeTimer.start(); }
    });
    connect(&m_saveTimer, &QTimer::timeout, this, &ChipDiagnosticsPanel::saveOptions);
    connect(&m_importWatcher, &QFutureWatcher<MeasuredNoiseFileResult>::finished, this, [this]() {
        if (m_shuttingDown) return;
        auto result = m_importWatcher.result();
        if (m_importCancel && m_importCancel->load()) result.error = QStringLiteral("Cancelled");
        m_noiseAcquiring = false;
        m_importCancel.reset();
        m_progress->setRange(0, 100);
        if (!result.error.isEmpty()) {
            setBusy(false); scheduleProbe(); m_status->setText(result.error); return;
        }
        const auto &data = *result.data;
        // Populate controls without transiently rescaling the previous capture.
        const QSignalBlocker fs(m_fs), gain(m_gain), tdm(m_tdm), duration(m_duration),
            low(m_low), high(m_high), fft(m_fft), ts(m_timestamp), quiet(m_quiet), limit(m_limit);
        m_fs->setValue(data.options.frameRate); m_gain->setValue(data.options.calibratedGain);
        m_tdm->setChecked(false); m_timestamp->setChecked(false);
        m_duration->setValue(data.options.seconds); m_low->setValue(data.options.bandLow);
        m_high->setValue(data.options.bandHigh); m_fft->setCurrentIndex(m_fft->findData(data.options.fftSize));
        m_quiet->setChecked(data.options.noExcitationConfirmed);
        m_limit->setValue(0);
        m_noise = data.rows; m_noiseOptions = data.options; m_frames = data.frames;
        m_noiseProvenance = result.provenance; m_noiseProvenance["import_path"] = property("noiseImportPath").toString();
        m_noiseEndpoint = QStringLiteral("离线文件 / %1").arg(QFileInfo(property("noiseImportPath").toString()).fileName());
        m_noiseChipId = result.provenance.value("test_id").toString();
        const auto sourceMeta = QJsonDocument::fromJson(result.provenance.value("source_metadata_json").toString().toUtf8()).object();
        m_noiseTime = sourceMeta.value("start_utc").toString(result.provenance.value("acquisition_label").toString());
        m_gaps = m_tsErrors = m_ingressDroppedFrames = 0;
        m_noiseStale = false; m_noiseSimulated = false; m_noiseComplete = true;
        m_noiseError.clear(); m_resultError.clear();
        m_streamCommand = QStringLiteral("offline_measured_noise");
        setBusy(false); rebuildResults(); selectLane(qBound(0, m_selectedLane, 255));
        m_progress->setValue(100);
        m_status->setText(QStringLiteral("历史实测噪声 · 增益按文件折合 · 原始连续性未验证 · 未连接硬件"));
    });
    connect(network, &NetworkState::networkChanged, this, [this]() {
        m_baseline = {};
        m_networkLabel->setText(endpoint(m_network));
        invalidateSnapshot(QStringLiteral("网络地址已改变"), true);
        if (m_busy) cancel();
    });
    if (hub->tdmContext()) connect(hub->tdmContext(), &TdmContext::changed, this, [this](bool enabled, bool) {
        if (!m_busy) m_tdm->setChecked(enabled);
    });
    connect(&m_exportWatcher, &QFutureWatcher<QString>::finished, this, [this]() {
        if (m_shuttingDown) return;
        m_export->setEnabled(!m_busy);
        const QString error = m_exportWatcher.result();
        m_status->setText(error.isEmpty() ? QStringLiteral("报告已导出") : error);
    });
}

ChipDiagnosticsPanel::~ChipDiagnosticsPanel() { shutdown(); }

int ChipDiagnosticsPanel::spiReplyBytes() const { return m_profile->currentData().toInt(); }

void ChipDiagnosticsPanel::buildUi() {
    // Same frame as the other plot pages: the shared parameter column on the left
    // (actions and every setting), results on the right.
    auto *outer = new QHBoxLayout(this);
    outer->setContentsMargins(6, 6, 6, 6); outer->setSpacing(10);
    auto *left = addPlotSidebar(outer, "preflightControls");
    auto *right = new QVBoxLayout; right->setContentsMargins(4, 2, 6, 4); right->setSpacing(10);
    outer->addLayout(right, 1);
    const auto cfg = m_config->load().value(QStringLiteral("ChipDiagnostics"));
    auto number = [](double low, double high, double value, const QString &suffix, int decimals = 1) {
        auto *spin = new CompactDoubleSpinBox; spin->setDecimals(decimals); spin->setRange(low, high);
        spin->setValue(value); spin->setSuffix(suffix); spin->setKeyboardTracking(false); return spin;
    };

    // Header: page name, provenance and the current state; no controls.
    auto *header = new QHBoxLayout; header->setSpacing(10);
    auto *title = new QLabel(QStringLiteral("启动检查")); title->setObjectName(QStringLiteral("preflightTitle"));
    header->addWidget(title);
    m_simBadge = new QLabel(QStringLiteral("模拟数据 · 非实板")); m_simBadge->setObjectName(QStringLiteral("preflightBadge"));
    m_simBadge->setProperty("state", "warning"); m_simBadge->hide(); header->addWidget(m_simBadge);
    m_summary = new QLabel; m_summary->setObjectName(QStringLiteral("preflightMeta"));
    m_summary->setMinimumWidth(0); m_summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    header->addWidget(m_summary, 1);
    right->addLayout(header);

    m_start = new QPushButton(QStringLiteral("SPI 检查"));
    m_start->setToolTip(QStringLiteral("仅执行配置备份、256路唯一REC写读验证与恢复；不启动采集或Spike检查"));
    m_scan = new QPushButton(QStringLiteral("仅读配置"));
    m_capture = new QPushButton(QStringLiteral("采集噪声"));
    m_capture->setProperty("variant", QStringLiteral("primary"));
    m_capture->setToolTip(QStringLiteral("直接采集并分析数据，不读取或写入SPI；输入折合增益由用户设置"));
    m_saveBaseline = new QPushButton(QStringLiteral("保存基准"));
    m_loadBaseline = new QPushButton(QStringLiteral("加载基准"));
    m_recover = new QPushButton(QStringLiteral("恢复原配置")); m_recover->setProperty("variant", QStringLiteral("danger")); m_recover->hide();
    m_cancel = new QPushButton(QStringLiteral("取消")); m_cancel->setEnabled(false); m_cancel->hide();
    m_export = new QPushButton(QStringLiteral("导出报告"));
    m_optionsToggle = new QPushButton(QStringLiteral("协议参数")); m_optionsToggle->setObjectName(QStringLiteral("preflightParams"));
    setPlotTool(m_optionsToggle, PlotTool::Settings); m_optionsToggle->setCheckable(true);
    m_importNoise = new QPushButton(QStringLiteral("⋯")); m_importNoise->setObjectName(QStringLiteral("preflightMore"));
    m_importNoise->setFixedWidth(32);
    m_importNoise->setToolTip(QStringLiteral("更多：导入实测噪声、仅读配置、保存或加载配置基准"));
    m_importNoise->setAccessibleName(QStringLiteral("更多操作"));
    auto *more = new QMenu(m_importNoise);
    auto *importAction = more->addAction(QStringLiteral("导入实测噪声文件…"));
    more->addSeparator();
    auto *readAction = more->addAction(QStringLiteral("仅读配置"));
    auto *saveAction = more->addAction(QStringLiteral("保存配置基准…"));
    auto *loadAction = more->addAction(QStringLiteral("加载配置基准…"));
    connect(importAction, &QAction::triggered, this, [this]() {
        const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("导入实测噪声"), QString(), QStringLiteral("Measured noise (*.nnoise)"));
        if (!path.isEmpty()) importNoiseFile(path);
    });
    connect(readAction, &QAction::triggered, m_scan, &QPushButton::click);
    connect(saveAction, &QAction::triggered, m_saveBaseline, &QPushButton::click);
    connect(loadAction, &QAction::triggered, m_loadBaseline, &QPushButton::click);
    connect(more, &QMenu::aboutToShow, this, [=]() {
        readAction->setEnabled(m_scan->isEnabled()); saveAction->setEnabled(m_saveBaseline->isEnabled());
        loadAction->setEnabled(m_loadBaseline->isEnabled());
    });
    m_importNoise->setMenu(more);

    // Protocol and configuration-check options are rarely changed; they stay in a dialog.
    m_optionsBox = new QFrame;
    m_optionsBox->setObjectName(QStringLiteral("preflightOptions"));
    auto *grid = new QGridLayout(m_optionsBox); grid->setContentsMargins(0, 0, 0, 0); grid->setHorizontalSpacing(10); grid->setVerticalSpacing(8);
    for (int col : {1, 3}) grid->setColumnStretch(col, 1);
    auto field = [grid](int row, int col, const QString &text, QWidget *widget) {
        grid->addWidget(new QLabel(text), row, col * 2); grid->addWidget(widget, row, col * 2 + 1);
    };
    m_chipId = new QLineEdit(cfg.value(QStringLiteral("chip_id"))); m_chipId->setPlaceholderText(QStringLiteral("芯片标识"));
    m_networkLabel = new QLabel(endpoint(m_network)); m_networkLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_networkLabel->setToolTip(endpoint(m_network));
    m_networkLabel->setMinimumWidth(0); m_networkLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    field(0, 0, QStringLiteral("芯片"), m_chipId); field(0, 1, QStringLiteral("网络"), m_networkLabel);
    m_profile = new QComboBox; m_profile->addItem(QStringLiteral("4100 B / word2"), 4100); m_profile->addItem(QStringLiteral("12 B / word2 (含内置dummy)"), 12);
    m_profile->setCurrentIndex(cfg.value(QStringLiteral("reply_bytes"), QStringLiteral("4100")).toInt() == 12 ? 1 : 0);
    field(1, 0, QStringLiteral("SPI协议"), m_profile);
    m_passes = new QComboBox; m_passes->addItem(QStringLiteral("双遍校验 (~154 s)"), 2); m_passes->addItem(QStringLiteral("单遍读取 (~77 s)"), 1);
    m_passes->setToolTip(QStringLiteral("仅控制仅读配置的遍数；完整检查先读一遍快照，再执行独立配置写读与恢复"));
    field(1, 1, QStringLiteral("扫描"), m_passes);
    m_streamProfile = new QComboBox; m_streamProfile->addItem(QStringLiteral("ctre / 当前端口"), QStringLiteral("ctre"));
    m_streamProfile->addItem(QStringLiteral("ctread / 同一控制口"), QStringLiteral("ctread"));
    m_streamProfile->setCurrentIndex(cfg.value(QStringLiteral("stream")) == QStringLiteral("ctread") ? 1 : 0);
    field(2, 0, QStringLiteral("数据协议"), m_streamProfile);
    const double savedFs = m_config->load().value(QStringLiteral("Signal")).value(QStringLiteral("sampling_rate"), QStringLiteral("20000")).toDouble();
    m_fs = number(1, 200000, cfg.value(QStringLiteral("fs"), QString::number(savedFs)).toDouble(), QStringLiteral(" Hz"));
    m_duration = number(1, 30, cfg.value(QStringLiteral("seconds"), QStringLiteral("4")).toDouble(), QStringLiteral(" s"));
    m_fft = new QComboBox; for (int n : {1024, 2048, 4096}) m_fft->addItem(QString::number(n), n);
    m_fft->setCurrentIndex(qMax(0, m_fft->findData(cfg.value(QStringLiteral("fft"), QStringLiteral("2048")).toInt())));
    m_low = number(0, 100000, cfg.value(QStringLiteral("low"), QStringLiteral("200")).toDouble(), QStringLiteral(" Hz"));
    m_high = number(0, 100000, cfg.value(QStringLiteral("high"), QStringLiteral("5000")).toDouble(), QStringLiteral(" Hz"));
    const double savedGain = cfg.value(QStringLiteral("gain"), QStringLiteral("60")).toDouble();
    m_gain = number(0.001, 10000, savedGain > 0 ? savedGain : 60.0, QStringLiteral(" ×"), 3);
    m_gain->setToolTip(QStringLiteral("噪声与软件Spike的输入折合增益；用户设置，不依赖SPI读回。默认60×并不代表已测得增益。"));
    m_limit = number(0, 100000, cfg.value(QStringLiteral("limit_uv"), QStringLiteral("0")).toDouble(), QStringLiteral(" µVrms"), 2);
    m_limit->setSpecialValueText(QStringLiteral("未设绝对限值")); field(2, 1, QStringLiteral("输入噪声限值"), m_limit);
    m_tdm = new QCheckBox(QStringLiteral("TDM / 全1024相对相位"));
    m_tdm->setChecked(m_hub->tdmContext() && m_hub->tdmContext()->enabled());
    connect(m_tdm,&QCheckBox::clicked,this,[this](bool enabled){
        auto *context=m_hub->tdmContext();
        m_tdm->setChecked(context->enabled());
        context->requestMode(enabled);
    });
    m_timestamp = new QCheckBox(QStringLiteral("已确认帧计数逐帧 +1"));
    m_quiet = new QCheckBox(QStringLiteral("已确认输入无激励"));
    grid->addWidget(m_tdm, 3, 0, 1, 2); grid->addWidget(m_timestamp, 3, 2, 1, 2);
    auto *advancedCommands = new QHBoxLayout;
    for (auto *b : {m_scan, m_saveBaseline, m_loadBaseline}) advancedCommands->addWidget(b);
    advancedCommands->addStretch(); grid->addLayout(advancedCommands, 4, 0, 1, 4);
    m_verificationLabel = new QLabel(QStringLiteral("REC写读检查需暂写并恢复；DAC不可读位和CT未验证"));
    m_verificationLabel->setObjectName(QStringLiteral("preflightMeta"));
    m_verificationLabel->setWordWrap(true); grid->addWidget(m_verificationLabel, 5, 0, 1, 4);
    m_low->setToolTip(QStringLiteral("原始PSD积分频带；修改后按已采集频谱重算，不改变时域滤波。"));
    m_high->setToolTip(m_low->toolTip());
    m_duration->setToolTip(QStringLiteral("下一次采集的时长，1–30秒；不会延长已导入的记录。"));
    m_fft->setToolTip(QStringLiteral("下一次采集的FFT长度；现有结果保留原FFT点数。"));

    m_optionsDialog = new QDialog(this);
    m_optionsDialog->setObjectName(QStringLiteral("preflightOptionsDialog"));
    m_optionsDialog->setWindowTitle(QStringLiteral("启动检查参数")); m_optionsDialog->resize(720, 320);
    auto *optionsLayout = new QVBoxLayout(m_optionsDialog);
    optionsLayout->setContentsMargins(18, 16, 18, 14); optionsLayout->setSpacing(10);
    auto *protocolTitle = new QLabel(QStringLiteral("配置检查与协议")); protocolTitle->setObjectName(QStringLiteral("preflightSection"));
    optionsLayout->addWidget(protocolTitle); optionsLayout->addWidget(m_optionsBox);
    optionsLayout->addStretch();
    auto *dialogButtons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(dialogButtons, &QDialogButtonBox::rejected, m_optionsDialog, &QDialog::reject);
    optionsLayout->addWidget(dialogButtons);
    connect(m_optionsToggle, &QPushButton::toggled, this, [this](bool visible) {
        if (visible) { m_optionsDialog->show(); m_optionsDialog->raise(); }
        else m_optionsDialog->hide();
    });
    connect(m_optionsDialog, &QDialog::finished, this, [this]() { m_optionsToggle->setChecked(false); });

    // Display filter and gain define the before/after spectra and every input-referred number.
    m_filterHp = number(50, 50000, cfg.value("filter_hp", "300").toDouble(), QStringLiteral(" Hz"), 0);
    m_filterLp = number(100, 100000, cfg.value("filter_lp", "6000").toDouble(), QStringLiteral(" Hz"), 0);
    m_filterOrder = new QComboBox; for (int order : {2,4,6,8}) m_filterOrder->addItem(QString::number(order), order);
    m_filterOrder->setCurrentIndex(qMax(0, m_filterOrder->findData(cfg.value("filter_order", "2").toInt())));
    m_filterNotch = new QComboBox; m_filterNotch->addItem(QStringLiteral("关闭"), 0);
    m_filterNotch->addItem(QStringLiteral("50 Hz"), 50); m_filterNotch->addItem(QStringLiteral("60 Hz"), 60);
    m_filterNotch->setCurrentIndex(qMax(0, m_filterNotch->findData(cfg.value("filter_notch", "0").toInt())));
    m_filterLp->setToolTip(QStringLiteral("实际低通截止不超过每路采样率的0.45倍；实际值显示在波形标题中。"));
    m_filterOrder->setToolTip(QStringLiteral("高通和低通各自的Butterworth阶数；不改变原始PSD积分值。"));

    m_probeEnabled = new QCheckBox(QStringLiteral("软件叠加 Spike")); m_probeEnabled->setChecked(cfg.value(QStringLiteral("probe_enabled"), QStringLiteral("1")) != QStringLiteral("0"));
    m_probeEnabled->setToolTip(QStringLiteral("在已采集的背景上叠加人工 Spike，只用于评估检出，不发送硬件刺激"));
    m_backgroundMode = new QComboBox;
    m_backgroundMode->addItems({QStringLiteral("当前通道原始"), QStringLiteral("全通道中位数"), QStringLiteral("全通道平均数")});
    m_backgroundMode->setCurrentIndex(qBound(0, cfg.value(QStringLiteral("probe_background_mode"), QStringLiteral("0")).toInt(), 2));
    m_backgroundMode->setToolTip(QStringLiteral("按有效通道带内RMS的中位数或算术平均数归一化当前通道背景；不对各路时域波形求平均"));
    m_showProbeTemplate = new QCheckBox(QStringLiteral("显示纯 Spike 模板"));
    m_showProbeTemplate->setChecked(cfg.value(QStringLiteral("probe_show_template"), QStringLiteral("1")) != QStringLiteral("0"));
    m_showProbeTemplate->setToolTip(QStringLiteral("人工双高斯双相模板，不是真实神经元记录；带通视图显示滤波后模板，原始ADC视图按背景均值平移"));
    m_backgroundInfo = new QLabel; m_backgroundInfo->setObjectName(QStringLiteral("preflightMeta")); m_backgroundInfo->setWordWrap(true);
    m_probeAmplitude = number(1, 10000, cfg.value(QStringLiteral("probe_amplitude_uv"), QStringLiteral("150")).toDouble(), QStringLiteral(" µV"), 1);
    m_probeWidth = number(0.2, 5, cfg.value(QStringLiteral("probe_width_ms"), QStringLiteral("1.6")).toDouble(), QStringLiteral(" ms"), 2);
    m_probeWidth->setToolTip(QStringLiteral("人工双相模板的总时长，不是负峰半高宽"));
    m_probeRate = number(1, 100, cfg.value(QStringLiteral("probe_rate_hz"), QStringLiteral("10")).toDouble(), QStringLiteral(" Hz"), 1);
    m_probeSigma = number(1, 12, cfg.value(QStringLiteral("probe_sigma"), QStringLiteral("4.5")).toDouble(), QStringLiteral(" ×RMS"), 1);
    m_probeRefractory = number(0.5, 10, cfg.value(QStringLiteral("probe_refractory_ms"), QStringLiteral("2.0")).toDouble(), QStringLiteral(" ms"), 1);

    // Parameter column, top to bottom in the order the check runs.
    auto *checks = addPlotSection(left, QStringLiteral("检查"));
    auto *runRow = new QHBoxLayout; runRow->setSpacing(6);
    runRow->addWidget(m_start, 1); runRow->addWidget(m_capture, 1);
    checks->addRow(runRow);
    checks->addRow(m_cancel);
    checks->addRow(m_recover);
    auto *toolRow = new QHBoxLayout; toolRow->setSpacing(6);
    toolRow->addWidget(m_optionsToggle, 1); toolRow->addWidget(m_export, 1); toolRow->addWidget(m_importNoise);
    checks->addRow(toolRow);

    auto *capture = addPlotSection(left, QStringLiteral("采集"));
    m_captureOptions = capture->parentWidget();
    capture->addRow(QStringLiteral("帧率"), m_fs);
    capture->addRow(QStringLiteral("时长"), m_duration);
    capture->addRow(QStringLiteral("FFT"), m_fft);
    auto *band = new QHBoxLayout; band->setSpacing(4);
    auto *dash = new QLabel(QStringLiteral("–")); dash->setAlignment(Qt::AlignCenter);
    band->addWidget(m_low, 1); band->addWidget(dash); band->addWidget(m_high, 1);
    capture->addRow(QStringLiteral("积分"), band);
    capture->addRow(m_quiet);

    auto *process = addPlotSection(left, QStringLiteral("处理"));
    process->addRow(QStringLiteral("高通"), m_filterHp);
    process->addRow(QStringLiteral("低通"), m_filterLp);
    process->addRow(QStringLiteral("阶数"), m_filterOrder);
    process->addRow(QStringLiteral("陷波"), m_filterNotch);
    process->addRow(QStringLiteral("折合增益"), m_gain);

    auto *probe = addPlotSection(left, QStringLiteral("Spike 注入"));
    probe->addRow(m_probeEnabled);
    probe->addRow(QStringLiteral("负峰幅度"), m_probeAmplitude);
    probe->addRow(QStringLiteral("模板时长"), m_probeWidth);
    probe->addRow(QStringLiteral("注入频率"), m_probeRate);
    probe->addRow(QStringLiteral("检出阈值"), m_probeSigma);
    probe->addRow(QStringLiteral("不应期"), m_probeRefractory);
    probe->addRow(QStringLiteral("背景"), m_backgroundMode);
    probe->addRow(m_backgroundInfo);
    probe->addRow(m_showProbeTemplate);
    left->addStretch(1);

    // Three step cards: status and result only; their actions are at the top of the column.
    auto *steps = new QHBoxLayout; steps->setSpacing(10);
    const QStringList stepTitles{QStringLiteral("配置与链路"), QStringLiteral("背景噪声"), QStringLiteral("Spike 验证")};
    for (int i = 0; i < 3; ++i) {
        auto *card = new QFrame; card->setObjectName(QStringLiteral("preflightCard"));
        card->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        auto *v = new QVBoxLayout(card); v->setContentsMargins(12, 9, 12, 9); v->setSpacing(5);
        auto *top = new QHBoxLayout; top->setSpacing(8);
        m_stepNumbers[i] = new QLabel(QString::number(i + 1)); m_stepNumbers[i]->setObjectName(QStringLiteral("preflightStepNumber"));
        m_stepNumbers[i]->setFixedSize(20, 20); m_stepNumbers[i]->setAlignment(Qt::AlignCenter);
        auto *name = new QLabel(stepTitles[i]); name->setObjectName(QStringLiteral("preflightStepTitle"));
        m_stepBadges[i] = new QLabel; m_stepBadges[i]->setObjectName(QStringLiteral("preflightBadge"));
        top->addWidget(m_stepNumbers[i]); top->addWidget(name); top->addStretch(); top->addWidget(m_stepBadges[i]);
        v->addLayout(top);
        m_stepCards[i] = card; m_stepLayouts[i] = v;
        steps->addWidget(card, 1);
    }
    auto noteLabel = [](const QString &text = {}) {
        auto *label = new QLabel(text); label->setObjectName(QStringLiteral("metricNote"));
        label->setMinimumWidth(0); label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred); return label;
    };
    for (int i = 0; i < 4; ++i) {
        m_kpiValues[i] = new QLabel(QStringLiteral("--"));
        m_kpiValues[i]->setObjectName(i == 0 ? QStringLiteral("metricHeadline") : i == 2 ? QStringLiteral("metricValueSmall") : QStringLiteral("metricValue"));
        m_kpiNotes[i] = i == 2 ? new YieldingLabel : noteLabel(QStringLiteral("等待检查"));
    }
    {
        auto *value = new QHBoxLayout; value->setSpacing(8); value->addWidget(m_kpiValues[0]); value->addStretch();
        m_stepLayouts[0]->addLayout(value);
        m_stepLayouts[0]->addWidget(m_kpiNotes[0]);
    }
    {
        auto *value = new QHBoxLayout; value->setSpacing(6);
        // When the card is narrow the unit captions give way first; the numbers never clip.
        auto *unit = new YieldingLabel(QStringLiteral("µVrms 中位"));
        auto *divider = new QFrame; divider->setObjectName(QStringLiteral("preflightDivider")); divider->setFixedSize(1, 14);
        m_kpiNotes[2]->setText(QStringLiteral("P95"));
        for (auto *caption : {static_cast<QLabel *>(unit), m_kpiNotes[2]}) caption->setObjectName(QStringLiteral("metricNote"));
        for (auto *number : {m_kpiValues[1], m_kpiValues[2]}) number->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
        value->addWidget(m_kpiValues[1], 0, Qt::AlignBaseline); value->addWidget(unit, 0, Qt::AlignBaseline);
        value->addSpacing(6); value->addWidget(divider, 0, Qt::AlignVCenter); value->addSpacing(6);
        value->addWidget(m_kpiValues[2], 0, Qt::AlignBaseline); value->addWidget(m_kpiNotes[2], 0, Qt::AlignBaseline); value->addStretch();
        m_stepLayouts[1]->addLayout(value);
        m_stepLayouts[1]->addWidget(m_kpiNotes[1]);
    }
    {
        auto *value = new QHBoxLayout; value->setSpacing(6);
        auto *unit = noteLabel(QStringLiteral("检出")); unit->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
        value->addWidget(m_kpiValues[3], 0, Qt::AlignBaseline); value->addWidget(unit, 0, Qt::AlignBaseline); value->addStretch();
        m_stepLayouts[2]->addLayout(value);
        m_stepLayouts[2]->addWidget(m_kpiNotes[3]);
    }
    m_progress = new QProgressBar; m_progress->setRange(0, 100); m_progress->setTextVisible(false);
    m_progress->setFixedHeight(4); m_progress->setObjectName(QStringLiteral("preflightProgress")); m_progress->hide();
    m_stepLayouts[0]->addWidget(m_progress);
    right->addLayout(steps);

    m_status = new QLabel(QStringLiteral("待机 · 原始数据未修改 · 软件叠加不产生硬件刺激"));
    m_status->setObjectName(QStringLiteral("preflightStatus"));
    m_status->setWordWrap(true); m_status->setMinimumWidth(0); m_status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    right->addWidget(m_status);

    auto *split = new QSplitter(Qt::Horizontal); split->setChildrenCollapsible(false); split->setHandleWidth(10);
    split->setMinimumSize(0, 0); split->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);

    // Left card: the array map, its quality summary and the attention list.
    auto *mapBox = new QFrame; mapBox->setObjectName(QStringLiteral("preflightCard"));
    mapBox->setMaximumWidth(300); mapBox->setMinimumWidth(220);
    auto *mapLayout = new QVBoxLayout(mapBox); mapLayout->setContentsMargins(12, 10, 12, 10); mapLayout->setSpacing(8);
    auto *mapHeader = new QHBoxLayout;
    auto *mapTitle = new QLabel(QStringLiteral("阵列噪声")); mapTitle->setObjectName(QStringLiteral("preflightSection"));
    m_mapMode = new QComboBox; m_mapMode->addItem(QStringLiteral("质量状态")); m_mapMode->addItem(QStringLiteral("带内噪声")); m_mapMode->setCurrentIndex(1);
    m_mapMode->setToolTip(QStringLiteral("按每个 ADC 的带内输出噪声着色，或按检查结果着色"));
    mapHeader->addWidget(mapTitle); mapHeader->addStretch(); mapHeader->addWidget(m_mapMode);
    mapLayout->addLayout(mapHeader);
    m_map = new ChipStatusMap; m_map->noiseMode = true; m_map->setMaximumHeight(320); mapLayout->addWidget(m_map, 2);
    m_mapLegend = new QLabel; m_mapLegend->setObjectName(QStringLiteral("preflightMeta")); m_mapLegend->setWordWrap(true); mapLayout->addWidget(m_mapLegend);
    m_qualityLabel = new QLabel; m_qualityLabel->setObjectName(QStringLiteral("preflightQuality")); mapLayout->addWidget(m_qualityLabel);
    auto *attentionHeader = new QHBoxLayout; attentionHeader->setSpacing(8);
    auto *anomalyTitle = new QLabel(QStringLiteral("关注项")); anomalyTitle->setObjectName(QStringLiteral("preflightSection"));
    m_attentionCount = new QLabel; m_attentionCount->setObjectName(QStringLiteral("preflightBadge")); m_attentionCount->hide();
    attentionHeader->addWidget(anomalyTitle); attentionHeader->addWidget(m_attentionCount); attentionHeader->addStretch();
    mapLayout->addLayout(attentionHeader);
    m_anomalies = new QListWidget; m_anomalies->setObjectName(QStringLiteral("preflightAnomalies"));
    m_anomalies->setMinimumHeight(70); m_anomalies->setWordWrap(true); m_anomalies->setIconSize(QSize(14, 14));
    mapLayout->addWidget(m_anomalies, 1);
    split->addWidget(mapBox);

    // Right card: one lane and its charts; a small toolbar picks the lane and the view.
    auto *signalPane = new QFrame; signalPane->setObjectName(QStringLiteral("preflightCard"));
    signalPane->setMinimumSize(0, 0); signalPane->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    auto *signalLayout = new QVBoxLayout(signalPane); signalLayout->setContentsMargins(12, 10, 12, 10); signalLayout->setSpacing(8);
    auto *selection = new QHBoxLayout; selection->setSpacing(8);
    m_laneSelect = new QSpinBox; m_laneSelect->setRange(0, 255); m_laneSelect->setPrefix(QStringLiteral("ADC ")); m_laneSelect->setKeyboardTracking(false);
    m_laneSelect->setFixedWidth(96); m_laneSelect->setObjectName(QStringLiteral("preflightLane"));
    selection->addWidget(m_laneSelect);
    m_laneIdentity = new QLabel; m_laneIdentity->setObjectName(QStringLiteral("preflightMeta"));
    m_laneIdentity->setMinimumWidth(0); m_laneIdentity->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    selection->addWidget(m_laneIdentity, 1);
    m_probeView = new QComboBox; m_probeView->addItem(QStringLiteral("带通 · 输入等效")); m_probeView->addItem(QStringLiteral("原始 ADC 电压")); selection->addWidget(m_probeView);
    m_probeView->addItem(QStringLiteral("未滤波 · 输入等效 AC"));
    m_probeWindow = new QComboBox; m_probeWindow->addItem(QStringLiteral("100 ms"), 100); m_probeWindow->addItem(QStringLiteral("250 ms"), 250); m_probeWindow->addItem(QStringLiteral("全片段"), 0); selection->addWidget(m_probeWindow);
    signalLayout->addLayout(selection);
    auto *results = new QHBoxLayout; results->setSpacing(8);
    m_probeMetrics = new QLabel; m_probeMetrics->setObjectName(QStringLiteral("preflightProbeMetrics")); m_probeMetrics->setTextFormat(Qt::RichText);
    results->addWidget(m_probeMetrics);
    m_probeInfo = new QToolButton; m_probeInfo->setObjectName(QStringLiteral("preflightInfo"));
    setPlotTool(m_probeInfo, PlotTool::Info); m_probeInfo->setAutoRaise(true); m_probeInfo->setAccessibleName(QStringLiteral("说明"));
    m_probeInfo->setToolTip(QStringLiteral("软件叠加实验：只在已采集数据上叠加人工双相模板，不发送硬件刺激，原始数据不变。\n"
                                           "折合增益为用户设定，并非 SPI 读回。这不是真实神经元分拣。"));
    results->addWidget(m_probeInfo);
    m_detail = new QLabel; m_detail->setObjectName(QStringLiteral("preflightLegend")); m_detail->setTextFormat(Qt::RichText);
    m_detail->setMinimumWidth(0); m_detail->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_detail->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    results->addWidget(m_detail, 1);
    signalLayout->addLayout(results);
    m_probeMessage = new QLabel(QStringLiteral("软件叠加待测 · 不发送硬件刺激命令")); m_probeMessage->setObjectName(QStringLiteral("preflightMeta"));
    m_probeMessage->setWordWrap(true); signalLayout->addWidget(m_probeMessage);

    m_timePlot = new WaveformWidget(QStringLiteral("等待连续时域片段"));
    m_charts = new QTabWidget; m_charts->setObjectName(QStringLiteral("preflightCharts"));
    auto *distributionPage = new QWidget; auto *dl = new QHBoxLayout(distributionPage); dl->setContentsMargins(0, 0, 0, 0);
    m_distribution = new WaveformWidget(QStringLiteral("全通道带内输出噪声")); m_histogram = new WaveformWidget(QStringLiteral("噪声分布直方图"));
    dl->addWidget(m_distribution, 2); dl->addWidget(m_histogram, 1);
    m_charts->addTab(distributionPage, QStringLiteral("噪声分布"));
    m_probePlot = new WaveformWidget(QStringLiteral("注入事件对齐 / 输入等效")); m_charts->addTab(m_probePlot, QStringLiteral("Spike 对齐"));
    m_psdPlot = new WaveformWidget; m_charts->addTab(m_psdPlot, QStringLiteral("背景频谱"));
    m_charts->addTab(m_timePlot, QStringLiteral("时域波形"));
    m_charts->setCurrentIndex(2);
    m_charts->setMinimumSize(0, 200); m_charts->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    signalLayout->addWidget(m_charts, 1);
    m_emptyHint = new QLabel(QStringLiteral("还没有通道结果\n\n点左侧「采集噪声」完成第 2 步后，这里显示所选通道的背景频谱、Spike 对齐、噪声分布和时域波形。\n左侧的处理和 Spike 注入参数可以提前设好。"));
    m_emptyHint->setObjectName(QStringLiteral("preflightEmpty")); m_emptyHint->setAlignment(Qt::AlignCenter); m_emptyHint->setWordWrap(true);
    m_emptyHint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored); m_emptyHint->hide();
    signalLayout->addWidget(m_emptyHint, 1);

    split->addWidget(signalPane); split->setStretchFactor(0, 0); split->setStretchFactor(1, 1); split->setSizes({280, 1000}); right->addWidget(split, 1);
    for (auto *plot : {m_distribution, m_histogram, m_timePlot, m_psdPlot, m_probePlot}) {
        plot->setMinimumSize(0, 100); plot->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored); plot->setMaxRenderPoints(2048);
        plot->setLegendVisible(false); plot->setDenseGrid(false);
    }
    // Do not stride-decimate a spike: the negative peak may occupy one sample.
    // These are bounded static snapshots, not full-rate live paint loops.
    m_timePlot->setMaxRenderPoints(0); m_probePlot->setMaxRenderPoints(0);
    for (auto *spin : {m_fs, m_duration, m_low, m_high})
        connect(spin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this]() { updateParamSummary(); });
    connect(m_fft, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() { updateParamSummary(); });
    connect(m_quiet, &QCheckBox::toggled, this, [this]() { updateParamSummary(); });
    updateParamSummary();
    connect(m_start, &QPushButton::clicked, this, [this]() { startScan(true); });
    connect(m_scan, &QPushButton::clicked, this, [this]() { startScan(false); });
    connect(m_capture, &QPushButton::clicked, this, &ChipDiagnosticsPanel::startPreflight);
    connect(m_cancel, &QPushButton::clicked, this, &ChipDiagnosticsPanel::cancel);
    connect(m_recover, &QPushButton::clicked, this, [this]() { startVerification(true); });
    connect(m_export, &QPushButton::clicked, this, &ChipDiagnosticsPanel::exportReport);
    connect(m_saveBaseline, &QPushButton::clicked, this, &ChipDiagnosticsPanel::saveBaseline);
    connect(m_loadBaseline, &QPushButton::clicked, this, &ChipDiagnosticsPanel::loadBaseline);
    connect(m_mapMode, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) { m_map->noiseMode = index == 1; rebuildResults(); });
    connect(m_laneSelect, qOverload<int>(&QSpinBox::valueChanged), this, &ChipDiagnosticsPanel::selectLane);
    connect(m_anomalies, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) { if (item->data(Qt::UserRole).isValid()) selectLane(item->data(Qt::UserRole).toInt()); });
    m_map->clicked = [this](int adc) {
        const bool tdm = m_noise.isEmpty() ? m_tdm->isChecked() : m_noiseOptions.tdm;
        int lane = tdm ? adc * 4 : adc;
        if (tdm && !m_noise.isEmpty()) for (int phase = 1; phase < 4; ++phase) {
            const int candidate = adc * 4 + phase;
            if (candidate >= m_noise.size()) break;
            if (m_map->noiseMode ? m_noise[candidate].bandRms > m_noise[lane].bandRms :
                m_noise[candidate].severity > m_noise[lane].severity) lane = candidate;
        }
        selectLane(lane);
    };
    for (auto *spin : {m_probeAmplitude, m_probeWidth, m_probeRate, m_probeSigma, m_probeRefractory})
        connect(spin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this]() { m_saveTimer.start(); scheduleProbe(); });
    connect(m_probeEnabled, &QCheckBox::toggled, this, [this]() { m_saveTimer.start(); scheduleProbe(); });
    connect(m_backgroundMode, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() { m_saveTimer.start(); scheduleProbe(); });
    connect(m_showProbeTemplate, &QCheckBox::toggled, this, [this]() { m_saveTimer.start(); renderProbe(); });
    connect(m_probeView, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() { renderProbe(); });
    connect(m_probeWindow, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() { renderProbe(); });
    for (auto *spin : {m_filterHp, m_filterLp})
        connect(spin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this]() { m_saveTimer.start(); scheduleProbe(); });
    for (auto *combo : {m_filterOrder, m_filterNotch})
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() { m_saveTimer.start(); scheduleProbe(); });
    for (auto *spin : {m_low, m_high}) connect(spin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &ChipDiagnosticsPanel::reintegrateNoise);
    for (auto *spin : {m_fs, m_duration, m_low, m_high, m_gain, m_limit})
        connect(spin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this]() { m_saveTimer.start(); });
    connect(m_gain, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this]() { rescaleNoise(); });
    connect(m_limit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this]() { rescaleNoise(); });
    for (auto *combo : {m_profile, m_streamProfile, m_fft})
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() { m_saveTimer.start(); });
    connect(m_chipId, &QLineEdit::textChanged, this, [this]() { m_baseline = {}; m_saveTimer.start(); invalidateSnapshot(QStringLiteral("芯片标识已改变"), true); });
    connect(m_profile, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() { invalidateSnapshot(QStringLiteral("SPI协议已改变")); });
    connect(m_fs, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this]() {
        m_high->setMaximum(m_fs->value() / (m_tdm->isChecked() ? 8 : 2));
    });
    connect(m_tdm, &QCheckBox::toggled, this, [this](bool tdm) {
        m_high->setMaximum(m_fs->value() / (tdm ? 8 : 2));
        if (m_noise.isEmpty()) rebuildResults();
    });
    m_high->setMaximum(m_fs->value() / (m_tdm->isChecked() ? 8 : 2));
}

void ChipDiagnosticsPanel::saveOptions() {
    auto cfg = m_config->load(); auto &s = cfg[QStringLiteral("ChipDiagnostics")];
    s[QStringLiteral("chip_id")] = m_chipId->text();
    s[QStringLiteral("reply_bytes")] = QString::number(m_profile->currentData().toInt());
    s[QStringLiteral("stream")] = m_streamProfile->currentData().toString();
    s[QStringLiteral("fs")] = QString::number(m_fs->value(), 'g', 12);
    s[QStringLiteral("seconds")] = QString::number(m_duration->value());
    s[QStringLiteral("fft")] = m_fft->currentData().toString();
    s[QStringLiteral("low")] = QString::number(m_low->value()); s[QStringLiteral("high")] = QString::number(m_high->value());
    s[QStringLiteral("gain")] = QString::number(m_gain->value()); s[QStringLiteral("limit_uv")] = QString::number(m_limit->value());
    s[QStringLiteral("probe_enabled")] = m_probeEnabled->isChecked() ? QStringLiteral("1") : QStringLiteral("0");
    s[QStringLiteral("probe_background_mode")] = QString::number(m_backgroundMode->currentIndex());
    s[QStringLiteral("probe_show_template")] = m_showProbeTemplate->isChecked() ? QStringLiteral("1") : QStringLiteral("0");
    s[QStringLiteral("probe_amplitude_uv")] = QString::number(m_probeAmplitude->value());
    s[QStringLiteral("probe_width_ms")] = QString::number(m_probeWidth->value());
    s[QStringLiteral("probe_rate_hz")] = QString::number(m_probeRate->value());
    s[QStringLiteral("probe_sigma")] = QString::number(m_probeSigma->value());
    s[QStringLiteral("probe_refractory_ms")] = QString::number(m_probeRefractory->value());
    s["filter_hp"] = QString::number(m_filterHp->value()); s["filter_lp"] = QString::number(m_filterLp->value());
    s["filter_order"] = m_filterOrder->currentData().toString(); s["filter_notch"] = m_filterNotch->currentData().toString();
    m_config->save(cfg);
}

namespace {
QString trimmedNumber(double value, int decimals)
{
    QString text = QString::number(value, 'f', decimals);
    if (text.contains(QLatin1Char('.'))) {
        while (text.endsWith(QLatin1Char('0'))) text.chop(1);
        if (text.endsWith(QLatin1Char('.'))) text.chop(1);
    }
    return text;
}
void repolish(QWidget *widget)
{
    widget->style()->unpolish(widget); widget->style()->polish(widget); widget->update();
}
}

void ChipDiagnosticsPanel::updateParamSummary() {
    if (!m_optionsToggle) return;
    m_optionsToggle->setText(QStringLiteral("协议参数"));
    m_optionsToggle->setToolTip(QStringLiteral("芯片标识、SPI 协议、扫描遍数、数据协议、输入噪声限值与 TDM"));
}

void ChipDiagnosticsPanel::setStepState(int step, const QString &badge, const char *state) {
    m_stepBadges[step]->setText(badge);
    if (m_stepBadges[step]->property("state").toString() != QLatin1String(state)) {
        m_stepBadges[step]->setProperty("state", state); repolish(m_stepBadges[step]);
        m_stepNumbers[step]->setProperty("state", state); repolish(m_stepNumbers[step]);
    }
}

NoiseDiagnosticOptions ChipDiagnosticsPanel::options() const {
    NoiseDiagnosticOptions o;
    o.frameRate = m_fs->value(); o.seconds = m_duration->value(); o.fftSize = m_fft->currentData().toInt();
    o.bandLow = m_low->value(); o.bandHigh = m_high->value(); o.tdm = m_tdm->isChecked();
    o.groupedTag20=m_hub->liveTagged(); o.wordBytes = m_hub->liveWordBytes(); o.checkTimestamp = m_timestamp->isChecked(); o.noExcitationConfirmed = m_quiet->isChecked();
    o.calibratedGain = m_gain->value(); o.inputLimitUv = m_limit->value(); return o;
}

bool ChipDiagnosticsPanel::canStart() {
    if (m_busy || m_shuttingDown) return false;
    QString reason;
    if (m_hub->isRunning() || m_hub->isRecording() || m_hub->state() == SessionHub::State::Stopping)
        reason = QStringLiteral("请先停止当前采集/回放/录制；诊断不会中断已有会话");
    else if (m_startGuard) reason = m_startGuard();
    if (!reason.isEmpty()) { m_status->setText(reason); return false; }
    return true;
}

void ChipDiagnosticsPanel::setBusy(bool busy) {
    m_busy = busy; m_optionsBox->setEnabled(!busy);
    m_captureOptions->setEnabled(!busy);
    for (auto *widget : QList<QWidget *>{m_filterHp, m_filterLp, m_filterOrder, m_filterNotch}) widget->setEnabled(!m_noiseAcquiring);
    m_backgroundMode->setEnabled(!m_noiseAcquiring);
    m_importNoise->setEnabled(!busy);
    m_optionsToggle->setEnabled(!busy);
    m_map->setEnabled(!m_noiseAcquiring); m_anomalies->setEnabled(!m_noiseAcquiring);
    if (busy) m_optionsToggle->setChecked(false);
    for (auto *widget : QList<QWidget *>{m_laneSelect, m_gain, m_probeEnabled, m_probeAmplitude, m_probeWidth, m_probeRate, m_probeSigma, m_probeRefractory}) widget->setEnabled(!m_noiseAcquiring);
    if (m_noiseAcquiring) scheduleProbe();
    for (auto *button : {m_start, m_scan, m_capture, m_saveBaseline, m_loadBaseline}) button->setEnabled(!busy);
    m_export->setEnabled(!busy && !m_exportWatcher.isRunning()); m_cancel->setEnabled(busy);
    m_cancel->setVisible(busy);
    m_start->setEnabled(!busy && !m_recoveryBlocked);
    m_capture->setEnabled(!busy && !m_recoveryBlocked);
    m_saveBaseline->setEnabled(!busy && !m_recoveryBlocked);
    m_recover->setVisible(m_recoveryBlocked); m_recover->setEnabled(!busy && m_recoveryBlocked);
    // The progress bar sits inside whichever step is running.
    const int running = m_noiseAcquiring ? 1 : 0;
    if (busy && m_progress->parentWidget() != m_stepCards[running]) m_stepLayouts[running]->addWidget(m_progress);
    m_progress->setVisible(busy);
    for (int i = 0; i < 3; ++i) {
        const bool active = busy && i == running;
        if (m_stepCards[i]->property("active").toBool() != active) { m_stepCards[i]->setProperty("active", active); repolish(m_stepCards[i]); }
    }
    emit busyChanged(busy);
    updateOverview();
}

void ChipDiagnosticsPanel::startPreflight() {
    startNoise();
}

void ChipDiagnosticsPanel::importNoiseFile(const QString &path) {
    if (m_busy || m_shuttingDown) return;
    setProperty("noiseImportPath", path);
    m_noiseAcquiring = true;
    m_importCancel = std::make_shared<std::atomic_bool>(false);
    setBusy(true); m_progress->setRange(0, 0);
    m_status->setText(QStringLiteral("正在读取历史实测噪声"));
    const auto cancelFlag = m_importCancel;
    m_importWatcher.setFuture(QtConcurrent::run([path, cancelFlag]() { return readMeasuredNoiseFile(path, cancelFlag); }));
}

void ChipDiagnosticsPanel::startScan(bool verifyRec) {
    if (!canStart()) return;
    refreshRecoveryState();
    if (verifyRec && m_recoveryBlocked) { m_status->setText(QStringLiteral("必须先恢复上次原配置")); return; }
    m_registers.clear(); m_verifyAfterScan = verifyRec;
    m_scanComplete = false; m_stale = false; m_staleReason.clear(); m_resultError.clear();
    m_endpoint = endpoint(m_network); m_scanTime = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    m_spiError.clear(); m_scanPasses = verifyRec ? 1 : m_passes->currentData().toInt();
    if (!m_recoveryBlocked) {
        m_verification = {};
        m_verificationLabel->setText(m_verifyAfterScan ? QStringLiteral("SPI检查：备份 -> 256个唯一REC值 -> 全表核对 -> 恢复；不启动噪声检查，DAC写验证跳过，CT不支持") :
                                                QStringLiteral("仅读配置：不执行独立写入验证，不改变工作配置"));
    }
    m_scanReplyBytes = m_profile->currentData().toInt(); m_snapshotChipId = m_chipId->text();
    m_simulated = m_simulationProvider && m_simulationProvider();
    if (!m_baseline.isEmpty() && (m_baseline.value(QStringLiteral("endpoint")).toString() != m_endpoint ||
        m_baseline.value(QStringLiteral("chip_id")).toString() != m_snapshotChipId ||
        m_baseline.value(QStringLiteral("simulation")).toBool() != m_simulated)) m_baseline = {};
    setBusy(true); rebuildResults(); m_progress->setValue(0);
    m_status->setText(QStringLiteral("只读扫描 REC / DAC · 每条间隔50 ms · %1").arg(m_simulated ? QStringLiteral("模拟数据，非芯片验收") : m_endpoint));
    m_scanWorker = new RegisterScanWorker(m_network->host(), m_network->port(), m_profile->currentData().toInt(), m_scanPasses, this);
    m_scanWorker->commandSpacingMs = m_protocolDelayMs;
    connect(m_scanWorker, &RegisterScanWorker::progress, this, [this](int done, int total) {
        m_progress->setValue(100 * done / total);
        m_status->setText(QStringLiteral("只读SPI %1 / %2 · 约剩 %3 秒").arg(done).arg(total).arg((total - done) * 150 / 1000));
    });
    connect(m_scanWorker, &QThread::finished, this, [this]() {
        if (m_shuttingDown || !m_scanWorker) return;
        auto *worker = m_scanWorker; m_scanWorker = nullptr;
        m_registers = std::move(worker->rows); m_scanComplete = worker->complete;
        m_resultError = worker->error; m_spiError = worker->error; worker->deleteLater();
        emit controlLinkResult(m_scanComplete, m_scanComplete ? QStringLiteral("256 ADC REC/DAC读回完成") : m_resultError);
        rebuildResults();
        if (m_scanComplete && m_verifyAfterScan && !m_stale) { startVerification(); return; }
        setBusy(false); rebuildResults();
        m_status->setText(m_scanComplete ? QStringLiteral("配置读取完成 · %1 · CT不支持读回").arg(m_scanTime) : QStringLiteral("扫描未完成：%1").arg(m_resultError));
    });
    m_scanWorker->start();
}

void ChipDiagnosticsPanel::refreshRecoveryState() {
    if (!QFile::exists(m_recoveryPath)) { m_recoveryBlocked = false; return; }
    QJsonObject metadata; QVector<RegisterReadback> rows; QString error;
    const bool valid = loadRegisterRecovery(m_recoveryPath, &metadata, &rows, &error);
    m_recoveryBlocked = !valid || metadata.value("restore_required").toBool();
    if (m_recoveryBlocked) {
        m_status->setText(QStringLiteral("原配置恢复待确认：%1\n仅在同一原芯片接回后执行恢复").arg(valid ? m_recoveryPath : error));
        m_verificationLabel->setText(QStringLiteral("恢复未确认，采集和SPI写入已锁定；快照：%1").arg(m_recoveryPath));
    }
}

void ChipDiagnosticsPanel::startVerification(bool recoveryOnly) {
    QVector<RegisterReadback> original = m_registers;
    QString chipId = m_snapshotChipId;
    if (recoveryOnly) {
        if (!canStart()) return;
        QJsonObject metadata; QString why;
        if (!loadRegisterRecovery(m_recoveryPath, &metadata, &original, &why)) { m_status->setText(why); return; }
        if (!metadata.value("restore_required").toBool()) { refreshRecoveryState(); setBusy(false); return; }
        if (metadata.value("host").toString().compare(m_network->host(), Qt::CaseInsensitive) != 0 ||
            metadata.value("port").toInt() != m_network->port() ||
            metadata.value("reply_bytes").toInt() != m_profile->currentData().toInt() ||
            metadata.value("chip_id").toString() != m_chipId->text()) {
            m_status->setText(QStringLiteral("恢复需要与快照相同的主机、控制口、SPI协议和芯片标识，不能写入另一块芯片")); return;
        }
        chipId = metadata.value("chip_id").toString();
        m_verifyAfterScan = false;
    } else {
        for (const auto &r : original) if (!r.valid || r.stimulationActive()) {
            setBusy(false); m_status->setText(QStringLiteral("原配置读回无效或存在未禁用的刺激输出，未执行任何测试写入")); return;
        }
    }
    setBusy(true);
    m_verifier = new RegisterVerificationWorker(m_network->host(), m_network->port(),
        m_profile->currentData().toInt(), original, m_recoveryPath, chipId, recoveryOnly, this);
    m_verifier->commandSpacingMs = m_protocolDelayMs;
    connect(m_verifier, &RegisterVerificationWorker::stageProgress, this,
            [this](const QString &stage, int channel, int done, int total, bool restoring) {
        m_progress->setValue(100 * done / total);
        m_cancel->setEnabled(!restoring);
        m_status->setText(QStringLiteral("%1 · Block%2 / Local%3 / CH%4 · %5/%6")
            .arg(stage).arg(channel / 4).arg(channel % 4).arg(channel).arg(done).arg(total));
    });
    connect(m_verifier, &QThread::finished, this, [this]() {
        if (m_shuttingDown || !m_verifier) return;
        auto *worker = m_verifier; m_verifier = nullptr;
        m_verification = worker->report; m_resultError = worker->error; m_spiError = worker->error;
        m_recoveryBlocked = worker->needsRecovery;
        const bool verified = worker->verified;
        const bool restored = worker->restorationConfirmed && !worker->needsRecovery;
        if (!worker->restoredRows.isEmpty()) m_registers = std::move(worker->restoredRows);
        worker->deleteLater();
        m_scanComplete = restored && m_registers.size() == 256;
        if (!restored) { m_stale = true; m_noiseStale = true; }
        m_verificationLabel->setText(QStringLiteral("REC独立配置：%1 · 原配置恢复：%2 · DAC写验证：跳过(bit0未知) · CT：不支持")
            .arg(verified ? QStringLiteral("通过") : QStringLiteral("未通过/未完成"))
            .arg(restored ? QStringLiteral("已确认") : QStringLiteral("未确认，已锁定")));
        rebuildResults();
        if (m_closeAfterRestore) {
            m_closeAfterRestore = false; setBusy(false);
            if (restored) { emit closeReady(); return; }
        }
        setBusy(false); rebuildResults();
        m_status->setText(m_resultError.isEmpty() ? QStringLiteral("独立配置检查结束，原REC已恢复；没有验证DAC不可读位或CT") : m_resultError);
    });
    m_verifier->start();
}

bool ChipDiagnosticsPanel::requestClose() {
    if (!m_verifier) return true;
    m_closeAfterRestore = true;
    cancel();
    return false;
}

void ChipDiagnosticsPanel::startNoise() {
    if (!canStart()) return;
    if(m_hub->tdmContext()->modeRequestsManaged())m_tdm->setChecked(m_hub->tdmContext()->enabled());
    refreshRecoveryState();
    if (m_recoveryBlocked) { m_status->setText(QStringLiteral("原配置恢复未确认，禁止采集；这不是SPI检查的前置要求")); return; }
    const auto o = options(); QString reason = o.validationError();
    if (!reason.isEmpty()) { m_status->setText(reason); return; }
    m_noise.clear(); m_noiseComplete = false; m_resultError.clear(); m_noiseOptions = o;
    m_noiseProvenance = {};
    m_noiseAcquiring = true;
    m_noiseError.clear(); m_noiseStale = false;
    m_noiseEndpoint = endpoint(m_network); m_noiseChipId = m_chipId->text();
    m_noiseSimulated = m_simulationProvider && m_simulationProvider();
    m_frames = m_gaps = m_tsErrors = m_ingressDroppedFrames = 0;
    m_streamCommand = m_streamProfile->currentData().toString();
    m_noiseTime = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    setBusy(true); m_progress->setValue(0);
    rebuildResults();
    // 2048 x 64-frame batches = 128 MiB. Absorbs simultaneous all-channel FFT
    // work at a TDM boundary without retaining an entire raw recording.
    m_queue = std::make_shared<ThreadSafeQueue<QByteArray>>(2048);
    m_hub->addSubscriber(m_queue);
    m_hub->tdmContext()->setEnabled(o.tdm);
    const bool single = m_streamProfile->currentData().toString() == QStringLiteral("ctread");
    if (!m_hub->start(m_network->host(), m_network->port(), single ? m_network->port() : m_network->dataPort(),
                      m_streamProfile->currentData().toString(), o.frameRate)) {
        m_hub->removeSubscriber(m_queue); m_queue.reset(); m_noiseAcquiring = false; setBusy(false);
        m_resultError = QStringLiteral("无法启动诊断采集"); m_noiseError = m_resultError; m_status->setText(m_resultError); return;
    }
    m_ownedSession = true;
    // Noise/probe scaling is explicitly user configured, never sourced from a
    // preceding SPI check or its possibly stale register snapshot.
    m_noiseWorker = new NoiseDiagnosticWorker(o, {}, m_queue, m_hub->timelineEpoch(), this);
    connect(m_noiseWorker, &NoiseDiagnosticWorker::progress, m_progress, &QProgressBar::setValue);
    connect(m_noiseWorker, &QThread::finished, this, [this]() {
        if (m_shuttingDown || !m_noiseWorker) return;
        auto *worker = m_noiseWorker; m_noiseWorker = nullptr;
        m_hub->removeSubscriber(m_queue); m_queue.reset();
        const auto stats = m_hub->statistics();
        m_noise = std::move(worker->result.rows); m_frames = worker->result.frames;
        m_gaps = worker->result.gaps; m_ingressDroppedFrames = stats.ingressDroppedFrames;
        m_tsErrors = worker->result.timestampErrors;
        m_noiseComplete = worker->complete; m_resultError = worker->error; m_noiseError = worker->error;
        worker->deleteLater();
        if (m_ownedSession) { m_ownedSession = false; m_hub->stop(); }
        if (m_gaps || m_ingressDroppedFrames) for (auto &r : m_noise) { r.severity = 3; r.issues << QStringLiteral("链路丢帧，结果不可用于验收"); }
        if (!m_noiseComplete) for (auto &r : m_noise) { r.severity = 3; r.issues << QStringLiteral("采集未完成"); }
        m_noiseAcquiring = false; setBusy(false); rebuildResults(); m_progress->setValue(m_noiseComplete ? 100 : m_progress->value());
        m_status->setText(m_noiseComplete ? QStringLiteral("短记录功能诊断完成 · %1 · 不等同稳态噪声验收").arg(m_noiseTime) : QStringLiteral("采集不完整：%1").arg(m_resultError));
    });
    m_noiseWorker->start();
    m_status->setText(QStringLiteral("采集 %1 · 每路 %2 Hz · %3–%4 Hz · 有界缓存，最多8段Hann谱平均")
        .arg(o.tdm ? QStringLiteral("1024相对相位") : QStringLiteral("256 ADC"))
        .arg(o.laneRate(), 0, 'f', 1).arg(o.bandLow).arg(o.bandHigh));
}

void ChipDiagnosticsPanel::reintegrateNoise() {
    if (m_noiseAcquiring || m_noise.isEmpty()) return;
    auto options = m_noiseOptions; options.bandLow = m_low->value(); options.bandHigh = m_high->value();
    const auto error = options.validationError();
    if (!error.isEmpty()) { m_status->setText(QStringLiteral("积分频带未应用：%1").arg(error)); return; }
    m_noiseOptions.bandLow = options.bandLow; m_noiseOptions.bandHigh = options.bandHigh;
    const double df = options.laneRate() / options.fftSize;
    for (auto &row : m_noise) {
        double power = 0, peak = 0;
        for (int k = 0; k < row.psd.size(); ++k) if (k*df >= options.bandLow && k*df <= options.bandHigh) {
            power += row.psd[k]*df; peak = qMax(peak, row.psd[k]*df);
        }
        row.bandRms = std::sqrt(qMax(0.0, power));
        row.issues.removeAll(QStringLiteral("窄带峰/疑似外部信号"));
        if (power > 0 && peak/power > 0.45) row.issues << QStringLiteral("窄带峰/疑似外部信号");
    }
    rescaleNoise();
    m_status->setText(QStringLiteral("已按原始频谱重新积分 %1–%2 Hz；未重新采集").arg(options.bandLow).arg(options.bandHigh));
}

void ChipDiagnosticsPanel::rescaleNoise() {
    if (m_noiseAcquiring || m_noise.isEmpty()) return;
    m_noiseOptions.calibratedGain = m_gain->value();
    m_noiseOptions.inputLimitUv = m_limit->value();
    for (auto &row : m_noise) {
        row.gain = m_gain->value(); row.inputGainKnown = true;
        row.inputRms = row.bandRms / row.gain;
        row.issues.removeAll(QStringLiteral("超过输入折合限值"));
        if (m_limit->value() > 0 && row.inputRms * 1e6 > m_limit->value()) row.issues << QStringLiteral("超过输入折合限值");
        if (row.severity < 3) row.severity = row.issues.isEmpty() ? 1 : 2;
    }
    rebuildResults();
}

void ChipDiagnosticsPanel::cancel() {
    if (m_importCancel) m_importCancel->store(true);
    m_verifyAfterScan = false;
    if (m_scanWorker) m_scanWorker->cancel();
    if (m_noiseWorker) m_noiseWorker->cancel();
    if (m_verifier) m_verifier->cancel();
    m_status->setText(m_verifier ? QStringLiteral("停止测试，正在恢复原配置；恢复完成前请勿断电") : QStringLiteral("正在取消，保留已完成的读回与诊断结果"));
}

void ChipDiagnosticsPanel::shutdown() {
    if (m_shuttingDown) return;
    m_shuttingDown = true;
    if (m_importCancel) m_importCancel->store(true);
    if (m_importWatcher.isRunning()) m_importWatcher.waitForFinished();
    m_probeTimer.stop(); ++m_probeRevision;
    if (m_saveTimer.isActive()) { m_saveTimer.stop(); saveOptions(); }
    if (m_verifier) { m_verifier->cancel(); m_verifier->wait(); delete m_verifier; m_verifier = nullptr; }
    if (m_scanWorker) { m_scanWorker->cancel(); m_scanWorker->wait(); delete m_scanWorker; m_scanWorker = nullptr; }
    if (m_noiseWorker) { m_noiseWorker->cancel(); m_noiseWorker->wait(); delete m_noiseWorker; m_noiseWorker = nullptr; }
    if (m_queue) { m_hub->removeSubscriber(m_queue); m_queue.reset(); }
    if (m_ownedSession) { m_ownedSession = false; m_hub->stop(); }
    if (m_exportWatcher.isRunning()) m_exportWatcher.waitForFinished();
    if (m_probeWatcher.isRunning()) m_probeWatcher.waitForFinished();
}

void ChipDiagnosticsPanel::invalidateSnapshot(const QString &reason, bool affectsNoise) {
    m_stale = true; m_staleReason = reason;
    if (affectsNoise) m_noiseStale = true;
    if (!m_verification.isEmpty() && !m_recoveryBlocked)
        m_verificationLabel->setText(QStringLiteral("历史独立配置验证结果：%1，需重新检查").arg(reason));
    if (!m_registers.isEmpty()) { m_status->setText(QStringLiteral("历史快照：%1，需重新读回").arg(reason)); rebuildResults(); }
    else { scheduleProbe(); updateOverview(); }
}

int ChipDiagnosticsPanel::registerSeverity(int adc) const {
    if (m_recoveryBlocked) return 3;
    if (!m_verification.isEmpty() && !m_verification.value("recovery_only").toBool() && !m_verification.value("rec_verified").toBool()) return 2;
    if (adc >= m_registers.size() || !m_registers[adc].valid) return m_scanTime.isEmpty() ? 0 : 3;
    const auto &r = m_registers[adc];
    if (m_stale || (m_scanPasses == 2 && !r.stable) || !(r.rec & 0x800) || (r.rec & 0x400) || r.stimulationActive()) return 2;
    const auto baselineRows = m_baseline.value(QStringLiteral("registers")).toArray();
    if (baselineRows.size() == 256) {
        const auto b = baselineRows[adc].toObject();
        if (b.value(QStringLiteral("rec")).toInt() != r.rec || b.value(QStringLiteral("dac_known")).toInt() != (r.dac & 0xfffe)) return 2;
    }
    return 1;
}

QString ChipDiagnosticsPanel::registerStatus(int adc) const {
    if (m_recoveryBlocked) return QStringLiteral("恢复未确认/操作已锁定");
    if (adc >= m_registers.size() || !m_registers[adc].valid) return QStringLiteral("未读回");
    if (m_stale) return QStringLiteral("历史快照/待更新");
    if (!m_verification.isEmpty()) {
        if (m_verification.value("rec_verified").toBool()) {
            const auto entries = m_verification.value("channels").toArray();
            const auto entry = adc < entries.size() ? entries[adc].toObject() : QJsonObject{};
            return QStringLiteral("通过 %1 / %2").arg(hexWord(entry.value("target_rec").toInt(), 3), hexWord(entry.value("actual_rec").toInt(), 3));
        }
        if (!m_verification.value("recovery_only").toBool()) return QStringLiteral("REC验证未通过/已恢复");
    }
    const auto &r = m_registers[adc];
    if (m_scanPasses == 2 && !r.stable) return QStringLiteral("两遍不一致");
    const auto baselineRows = m_baseline.value(QStringLiteral("registers")).toArray();
    if (baselineRows.size() == 256) {
        const auto b = baselineRows[adc].toObject();
        if (b.value(QStringLiteral("rec")).toInt() != r.rec || b.value(QStringLiteral("dac_known")).toInt() != (r.dac & 0xfffe)) return QStringLiteral("与基准不同");
        return QStringLiteral("与基准一致 (可读位)");
    }
    return m_scanPasses == 2 ? QStringLiteral("读回稳定/无基准") : QStringLiteral("已读回/单遍");
}

void ChipDiagnosticsPanel::rebuildResults() {
    const bool tdm = m_noise.isEmpty() ? m_tdm->isChecked() : m_noiseOptions.tdm;
    const int count = m_noise.isEmpty() ? (tdm ? 1024 : 256) : m_noise.size();
    m_map->severity.fill(0, 256);
    m_map->metric.fill(std::numeric_limits<double>::quiet_NaN(), 256);
    int measured = 0, warnings = 0, invalid = 0;
    QVector<double> distribution(count, std::numeric_limits<double>::quiet_NaN()), channelIds(count), values;
    QVector<int> attention;
    for (int lane = 0; lane < count; ++lane) {
        const int adc = tdm ? lane / 4 : lane;
        channelIds[lane] = lane;
        int severity = 0;
        if (lane < m_noise.size() && m_noise[lane].samples) {
            const auto &r = m_noise[lane]; ++measured;
            severity = qMax(severity, r.severity);
            const double v = r.bandRms * 1e6;
            const double old = m_map->metric[adc];
            m_map->metric[adc] = std::isfinite(old) ? qMax(old, v) : v;
            if (r.windows >= 2 && r.severity < 3) { distribution[lane] = v; values << v; }
            QStringList localIssues = r.issues;
            localIssues.removeAll(QStringLiteral("输入无激励未确认"));
            if (r.severity >= 2 && !localIssues.isEmpty()) attention << lane;
            if (r.severity == 2) ++warnings;
            if (r.severity == 3) ++invalid;
        }
        m_map->severity[adc] = qMax(m_map->severity[adc], severity);
    }
    m_countMeasured = measured; m_countWarn = warnings; m_countInvalid = invalid;
    m_qualityLabel->setText(QStringLiteral("有数据 %1 / %2   ·   待核实 %3   ·   无效 %4").arg(measured).arg(count).arg(warnings).arg(invalid));
    std::sort(attention.begin(), attention.end(), [this](int a, int b) {
        if (m_noise[a].severity != m_noise[b].severity) return m_noise[a].severity > m_noise[b].severity;
        return m_noise[a].bandRms > m_noise[b].bandRms;
    });
    // One entry per ADC and issue: four TDM phases with the same fault are one finding.
    struct Finding { int adc, severity; QString issue; QVector<int> lanes; double peak; };
    QVector<Finding> findings;
    for (int lane : attention) {
        const auto &r = m_noise[lane]; const int adc = tdm ? lane / 4 : lane;
        const QString issue = r.issues.value(0);
        auto it = std::find_if(findings.begin(), findings.end(), [&](const Finding &f) {
            return f.adc == adc && f.severity == r.severity && f.issue == issue;
        });
        if (it == findings.end()) findings.push_back({adc, r.severity, issue, {lane}, r.bandRms * 1e6});
        else { it->lanes << lane; it->peak = qMax(it->peak, r.bandRms * 1e6); }
    }
    auto dot = [](const QColor &color) {
        QPixmap pm(28, 28); pm.setDevicePixelRatio(2); pm.fill(Qt::transparent);
        QPainter p(&pm); p.setRenderHint(QPainter::Antialiasing); p.setPen(Qt::NoPen); p.setBrush(color);
        p.drawEllipse(QRectF(2, 2, 10, 10)); return QIcon(pm);
    };
    m_anomalies->clear();
    for (int i = 0; i < qMin(6, int(findings.size())); ++i) {
        const auto &f = findings[i];
        QString name = QStringLiteral("ADC %1").arg(f.adc);
        if (tdm) {
            QStringList phases; for (int lane : f.lanes) phases << QStringLiteral("P%1").arg(lane % 4);
            name += f.lanes.size() == 4 ? QStringLiteral(" · P0–P3") : QStringLiteral(" · ") + phases.join(QStringLiteral(", "));
        }
        const QString value = f.peak > 0 ? QStringLiteral("  ·  %1 µVrms").arg(f.peak, 0, 'f', 1) : QString();
        auto *item = new QListWidgetItem(dot(f.severity == 3 ? m_errorColor : m_warnColor), QStringLiteral("%1%2\n%3").arg(name, value, f.issue));
        item->setData(Qt::UserRole, f.lanes.first());
        QStringList tips; for (int lane : f.lanes) tips << m_noise[lane].issues.join(QStringLiteral("；"));
        item->setToolTip(tips.join(QStringLiteral("\n")));
        m_anomalies->addItem(item);
    }
    if (measured && !m_noiseOptions.noExcitationConfirmed) {
        auto *condition = new QListWidgetItem(dot(m_warnColor), QStringLiteral("全局条件\n输入无激励未确认")); m_anomalies->insertItem(0, condition);
    }
    if (findings.isEmpty()) m_anomalies->addItem(measured ? QStringLiteral("当前记录未发现逐路告警") : QStringLiteral("等待采集结果"));
    else if (findings.size() > 6) m_anomalies->addItem(QStringLiteral("其余 %1 项已保留在报告中").arg(findings.size() - 6));
    m_attentionCount->setText(QString::number(findings.size()));
    m_attentionCount->setVisible(!findings.isEmpty());
    if (m_attentionCount->property("state").toString() != QStringLiteral("error")) { m_attentionCount->setProperty("state", "error"); repolish(m_attentionCount); }
    const bool simulated = m_noise.isEmpty() ? m_simulated : m_noiseSimulated;
    m_simBadge->setVisible(simulated && (!m_noise.isEmpty() || !m_registers.isEmpty()));
    m_summary->setText(m_noise.isEmpty()
        ? QStringLiteral("%1 · 尚未采集噪声").arg(endpoint(m_network))
        : QStringLiteral("%1 路 · 每路 %2 Hz · 积分 %3–%4 Hz · %5 · 增益 %6×（用户设定）")
            .arg(count).arg(trimmedNumber(m_noiseOptions.laneRate(), 1)).arg(m_noiseOptions.bandLow).arg(m_noiseOptions.bandHigh)
            .arg(m_noiseStale ? QStringLiteral("已过期") : m_noiseTime)
            .arg(m_noiseOptions.calibratedGain));
    m_summary->setToolTip(m_summary->text());
    const bool hasData = !m_noise.isEmpty() || m_noiseAcquiring;
    m_charts->setVisible(hasData); m_emptyHint->setVisible(!hasData);
    const double maximum = values.isEmpty() ? 1 : qMax(1e-6, *std::max_element(values.begin(), values.end()) * 1.1);
    // Include invalid records in the map range so a large invalid reading cannot
    // quietly be clipped to the same color as a much smaller valid one.
    m_map->metricMax = maximum;
    for (double v : m_map->metric) if (std::isfinite(v)) m_map->metricMax = qMax(m_map->metricMax, v * 1.1);
    m_mapLegend->setText(m_noise.isEmpty() && !m_noiseAcquiring
        ? QStringLiteral("完成「背景噪声」后，按每个 ADC 的带内噪声着色并列出关注项")
        : m_map->noiseMode
        ? QStringLiteral("ADC 输出%1 · 斜纹为无效 · 按 Block 物理排布").arg(tdm ? QStringLiteral(" · 四相取最大") : QString())
        : QStringLiteral("按 Block 物理排布 · 悬停查看 ADC 编号"));
    m_map->update();
    m_distribution->setTitle(QStringLiteral("带内输出噪声 / %1 路可用频谱").arg(values.size()));
    m_distribution->setAxisLabels(tdm ? QStringLiteral("相对 ELE") : QStringLiteral("ADC"), QStringLiteral("输出 (µVrms)"));
    m_distribution->setSeries({{distribution, channelIds, m_curveColor, {}}});
    m_distribution->setXRange(0, qMax(1, count - 1)); m_distribution->setYRange(0, maximum);
    QVector<double> bins(24, 0), centers, heights;
    for (double value : values) ++bins[qBound(0, int(value / maximum * 24), 23)];
    for (int i = 0; i < 24; ++i) {
        centers << i * maximum / 24 << i * maximum / 24 << (i + 1) * maximum / 24 << (i + 1) * maximum / 24;
        heights << 0 << bins[i] << bins[i] << 0;
    }
    m_histogram->setAxisLabels(QStringLiteral("输出 (µVrms)"), QStringLiteral("通道数"));
    m_histogram->setSeries({{heights, centers, m_probeColor, {}}}); m_histogram->setXRange(0, maximum);
    m_histogram->setYRange(0, qMax(1.0, *std::max_element(bins.begin(), bins.end()) * 1.1));
    {
        QSignalBlocker blocker(m_laneSelect);
        const bool wasTdm = m_laneSelect->maximum() == 1023;
        if (tdm != wasTdm) m_selectedLane = tdm ? m_selectedLane * 4 : m_selectedLane / 4;
        m_laneSelect->setPrefix(tdm ? QStringLiteral("ELE ") : QStringLiteral("ADC "));
        m_laneSelect->setMaximum(count - 1);
        m_selectedLane = qBound(0, m_selectedLane, count - 1); m_laneSelect->setValue(m_selectedLane);
    }
    selectLane(m_selectedLane);
    updateOverview();
}

void ChipDiagnosticsPanel::updateOverview() {
    int read = 0, held = 0, off = 0;
    for (const auto &r : m_registers) if (r.valid) { ++read; if (!(r.rec & 0x800)) ++held; if (r.rec & 0x400) ++off; }
    const bool badData = m_gaps || m_ingressDroppedFrames || m_tsErrors || (!m_noiseComplete && !m_noise.isEmpty());
    m_kpiValues[0]->setText(m_recoveryBlocked ? QStringLiteral("待恢复") : m_busy ? QStringLiteral("检查中") :
        m_stale && read ? QStringLiteral("SPI已过期") : badData ? QStringLiteral("数据异常") : !m_spiError.isEmpty() ? QStringLiteral("SPI未完成") :
        held || off ? QStringLiteral("状态待核实") : read == 256 ? QStringLiteral("配置可读") : m_noiseComplete ? QStringLiteral("数据可用") : QStringLiteral("待检查"));
    m_kpiNotes[0]->setText(m_recoveryBlocked ? QStringLiteral("操作已锁定") :
        held || off ? QStringLiteral("RST保持 %1 · REC关闭 %2").arg(held).arg(off) :
        m_gaps || m_ingressDroppedFrames || m_tsErrors ? QStringLiteral("数据连续性异常") :
        m_noiseComplete ? QStringLiteral("SPI%1 · %2").arg(m_scanComplete ? QStringLiteral("已检查") : QStringLiteral("未检查"),
            m_noiseOptions.checkTimestamp ? QStringLiteral("时间戳已检") : QStringLiteral("时间戳未检")) :
        !read && m_spiError.isEmpty() ? QStringLiteral("读写验证 256 路配置，完成后恢复原配置") :
        QStringLiteral("%1 / 256 · 写入验证%2").arg(read).arg(m_verification.value("rec_verified").toBool() ? QStringLiteral("通过") : QStringLiteral("未覆盖")));
    if (m_errorColor.isValid()) m_kpiValues[0]->setStyleSheet(QStringLiteral("color:%1;").arg(
        (m_recoveryBlocked || badData ? m_errorColor : held || off || (m_stale && read) || !m_spiError.isEmpty() ? m_warnColor : m_textColor).name()));
    const bool spiRunning = m_busy && !m_noiseAcquiring;
    if (m_recoveryBlocked) setStepState(0, QStringLiteral("待恢复"), "error");
    else if (spiRunning) setStepState(0, QStringLiteral("进行中"), "info");
    else if (!m_spiError.isEmpty()) setStepState(0, QStringLiteral("未完成"), "warning");
    else if (m_stale && read) setStepState(0, QStringLiteral("已过期"), "warning");
    else if (held || off) setStepState(0, QStringLiteral("待核实"), "warning");
    else if (read == 256 && m_scanComplete) setStepState(0, QStringLiteral("通过"), "success");
    else setStepState(0, QStringLiteral("未开始"), "neutral");
    m_start->setText(read || !m_spiError.isEmpty() ? QStringLiteral("重新检查") : QStringLiteral("SPI 检查"));
    if (m_noiseAcquiring) setStepState(1, QStringLiteral("采集中"), "info");
    else if (m_noise.isEmpty()) setStepState(1, QStringLiteral("未开始"), "neutral");
    else if (m_noiseStale) setStepState(1, QStringLiteral("已过期"), "warning");
    else if (badData) setStepState(1, QStringLiteral("数据异常"), "error");
    else if (m_countInvalid) setStepState(1, QStringLiteral("%1 路无效").arg(m_countInvalid), "warning");
    else if (m_countWarn) setStepState(1, QStringLiteral("%1 路待核实").arg(m_countWarn), "warning");
    else setStepState(1, QStringLiteral("通过"), "success");
    m_capture->setText(m_noise.isEmpty() ? QStringLiteral("采集噪声") : QStringLiteral("重新采集"));
    QVector<double> usable;
    for (const auto &r : m_noise) if (r.samples && r.windows >= 2 && r.severity < 3 && std::isfinite(r.inputRms)) usable << r.inputRms * 1e6;
    std::sort(usable.begin(), usable.end());
    auto percentile = [&usable](double p) {
        const double index = (usable.size() - 1) * p; const int lo = int(std::floor(index)), hi = int(std::ceil(index));
        return usable[lo] * (hi - index) + usable[hi] * (index - lo) + (lo == hi ? usable[lo] : 0.0);
    };
    m_kpiValues[1]->setText(usable.isEmpty() ? QStringLiteral("--") : QString::number(percentile(0.5), 'f', 2));
    m_kpiValues[2]->setText(usable.isEmpty() ? QStringLiteral("--") : QString::number(percentile(0.95), 'f', 2));
    m_kpiNotes[1]->setText(m_noise.isEmpty() ? QStringLiteral("计算每路输入折合噪声，不读写 SPI")
        : QStringLiteral("%1 / %2 路可用 · 输入折合").arg(usable.size()).arg(m_noise.size()));
    m_kpiNotes[0]->setToolTip(m_kpiNotes[0]->text());
    m_kpiNotes[1]->setToolTip(m_kpiNotes[1]->text());
    const bool current = m_probeResultLane == m_selectedLane && m_probeResult.ok && !m_noiseAcquiring && !m_noiseStale;
    const bool tdm = m_noise.isEmpty() ? m_tdm->isChecked() : m_noiseOptions.tdm;
    const QString lane = QStringLiteral("%1 %2").arg(tdm ? QStringLiteral("ELE") : QStringLiteral("ADC")).arg(m_selectedLane);
    if (!m_probeEnabled->isChecked()) {
        m_kpiValues[3]->setText(QStringLiteral("--")); m_kpiNotes[3]->setText(QStringLiteral("软件叠加已关闭，仅观察原信号"));
        setStepState(2, QStringLiteral("已关闭"), "neutral");
    } else if (current && !m_probeResult.injectedPeaks.isEmpty()) {
        const auto &r = m_probeResult; const int injected = r.injectedPeaks.size();
        m_kpiValues[3]->setText(QStringLiteral("%1 / %2").arg(r.matched).arg(injected));
        m_kpiNotes[3]->setText(QStringLiteral("%1 · 软件注入 %2 µV").arg(lane, trimmedNumber(r.config.amplitudeUv, 1)));
        if (r.clipped || injected < 3 || r.overlaps) setStepState(2, QStringLiteral("需核实"), "warning");
        else if (r.matched >= 0.9 * injected && r.peakToNoise >= r.config.thresholdSigma && r.extra <= 1) setStepState(2, QStringLiteral("通过"), "success");
        else if (r.matched >= 0.5 * injected) setStepState(2, QStringLiteral("边界"), "warning");
        else setStepState(2, QStringLiteral("不易检出"), "error");
    } else {
        m_kpiValues[3]->setText(QStringLiteral("--"));
        const bool waiting = m_noise.isEmpty() || m_noiseAcquiring || m_noiseStale;
        m_kpiNotes[3]->setText(waiting ? QStringLiteral("噪声采集后自动叠加软件 Spike 评估")
                                       : QStringLiteral("%1 · 正在评估").arg(lane));
        setStepState(2, waiting ? QStringLiteral("等待噪声") : QStringLiteral("评估中"), waiting ? "neutral" : "info");
    }
    m_kpiNotes[3]->setToolTip(m_kpiNotes[3]->text());
}

void ChipDiagnosticsPanel::selectLane(int lane) {
    const bool tdm = m_noise.isEmpty() ? m_tdm->isChecked() : m_noiseOptions.tdm;
    const int count = m_noise.isEmpty() ? (tdm ? 1024 : 256) : m_noise.size();
    m_selectedLane = qBound(0, lane, count - 1);
    { QSignalBlocker blocker(m_laneSelect); m_laneSelect->setValue(m_selectedLane); }
    const int adc = tdm ? m_selectedLane / 4 : m_selectedLane;
    m_map->selected = adc; m_map->update();
    if (m_selectedLane >= m_noise.size() || !m_noise[m_selectedLane].samples) {
        m_laneIdentity->setText(tdm ? QStringLiteral("ADC %1 · P%2 · 尚无采集数据").arg(adc).arg(m_selectedLane % 4)
                                    : QStringLiteral("尚无采集数据"));
        m_laneIdentity->setToolTip({});
        m_psdPlot->setSeries({}); scheduleProbe(); return;
    }
    const auto &r = m_noise[m_selectedLane]; const double fs = m_noiseOptions.laneRate();
    const QString label = tdm ? QStringLiteral("ADC%1 / P%2 / ELE%3").arg(adc).arg(m_selectedLane % 4).arg(m_selectedLane) : QStringLiteral("ADC%1").arg(adc);
    m_laneIdentity->setText(QStringLiteral("%1%2 Hz/路 · 增益 %3×")
        .arg(tdm ? QStringLiteral("ADC %1 · P%2 · ").arg(adc).arg(m_selectedLane % 4) : QString())
        .arg(trimmedNumber(fs, 1), trimmedNumber(r.gain, 3)));
    m_laneIdentity->setToolTip(QStringLiteral("%1 · 每路 %2 Hz · 增益 %3×（用户设定，非 SPI 确认）· 软件叠加，原数据不变")
        .arg(label, trimmedNumber(fs, 1), trimmedNumber(r.gain, 3)));
    QVector<double> frequency(r.psd.size()), asd(r.psd.size());
    for (int i = 0; i < frequency.size(); ++i) {
        frequency[i] = i * fs / m_noiseOptions.fftSize;
        asd[i] = std::log10(qMax(1e-18, std::sqrt(r.psd[i])));
    }
    m_psdPlot->setTitle(label + QStringLiteral(" · 原背景输出 ASD"));
    m_psdPlot->setAxisLabels(QStringLiteral("频率 (Hz)"), QStringLiteral("V/√Hz")); m_psdPlot->setYLog10Labels(true);
    m_psdPlot->setSeries({{asd, frequency, m_curveColor, {}}}); m_psdPlot->setXRange(0, fs / 2);
    if (!asd.isEmpty()) {
        const auto range = std::minmax_element(asd.begin(), asd.end());
        m_psdPlot->setYRange(qMax(-12.0, *range.first - 0.3), qMax(-11.0, *range.second + 0.3));
    }
    scheduleProbe();
}

void ChipDiagnosticsPanel::scheduleProbe() {
    ++m_probeRevision; m_probeResult = {}; m_probeResultLane = -1;
    renderSpectrum();
    m_backgroundInfo->clear();
    m_probeMetrics->setText(QStringLiteral("检出 <b>-- / --</b> &nbsp;·&nbsp; 漏检 <b>--</b> &nbsp;·&nbsp; 额外候选 <b>--</b>"));
    m_probePlot->setSeries({});
    if (m_noiseAcquiring || m_noiseStale || m_selectedLane >= m_noise.size() || !m_noise[m_selectedLane].samples) {
        m_probeTimer.stop(); m_probePending = false; m_timePlot->setSeries({});
        m_probeMessage->setText(m_noiseAcquiring ? QStringLiteral("正在采集，等待完整时域片段") :
            m_noiseStale && !m_noise.isEmpty() ? QStringLiteral("快照已过期，请重新采集") : QStringLiteral("软件叠加待测 · 不发送硬件刺激命令"));
        updateOverview(); return;
    }
    const auto &row = m_noise[m_selectedLane];
    if (!m_noiseComplete || row.severity >= 3 || row.probeVolts.isEmpty()) {
        m_probeTimer.stop(); m_probePending = false;
        QVector<double> time(row.preview.size());
        for (int i = 0; i < time.size(); ++i) time[i] = i * 1000.0 / m_noiseOptions.laneRate();
        m_timePlot->setTitle(QStringLiteral("无效记录 / 原始ADC电压"));
        m_timePlot->setAxisLabels(QStringLiteral("时间 (ms)"), QStringLiteral("ADC (V)"));
        m_timePlot->setSeries({{row.preview, time, m_mutedCurveColor, {}}});
        m_timePlot->setXRange(0, time.isEmpty() ? 1 : qMax(0.001, time.last()));
        m_timePlot->setYRange(0, 1.8);
        m_probeMessage->setText(QStringLiteral("记录不完整、恒定码或连续性异常，暂不评估Spike"));
        updateOverview(); return;
    }
    m_timePlot->setSeries({});
    m_probeMessage->setText(QStringLiteral("正在分析当前通道的背景与软件叠加结果"));
    m_probeTimer.start(); updateOverview();
}

void ChipDiagnosticsPanel::launchProbe() {
    if (m_shuttingDown || m_noiseAcquiring || m_noiseStale || m_selectedLane >= m_noise.size()) return;
    if (m_probeWatcher.isRunning()) { m_probePending = true; return; }
    const auto &row = m_noise[m_selectedLane];
    if (row.probeVolts.isEmpty() || row.severity >= 3 || !m_noiseComplete) return;
    SpikeProbeConfig cfg;
    cfg.enabled = m_probeEnabled->isChecked(); cfg.sampleRate = m_noiseOptions.laneRate(); cfg.gain = row.gain;
    cfg.amplitudeUv = m_probeAmplitude->value(); cfg.widthMs = m_probeWidth->value();
    cfg.rateHz = m_probeRate->value(); cfg.thresholdSigma = m_probeSigma->value();
    cfg.refractoryMs = m_probeRefractory->value();
    cfg.highpassHz = m_filterHp->value(); cfg.lowpassHz = m_filterLp->value();
    cfg.filterOrder = m_filterOrder->currentData().toInt(); cfg.notchHz = m_filterNotch->currentData().toInt();
    const auto rows = m_noise; const auto options = m_noiseOptions;
    const int lane = m_selectedLane, mode = m_backgroundMode->currentIndex();
    m_runningProbeRevision = m_probeRevision;
    m_probePending = false;
    m_probeWatcher.setFuture(QtConcurrent::run([rows, options, lane, mode, cfg]() {
        const auto background = prepareProbeBackground(rows, options, lane, mode);
        SpikeProbeResult result;
        if (background.error.isEmpty()) result = evaluateSpikeProbe(background.volts, cfg);
        else { result.config = cfg; result.error = background.error; }
        result.backgroundSource = background.metadata;
        return result;
    }));
}

void ChipDiagnosticsPanel::renderSpectrum() {
    if (m_selectedLane < 0 || m_selectedLane >= m_noise.size() || m_noiseAcquiring) {
        m_psdPlot->setSeries({}); return;
    }
    const auto &row = m_noise[m_selectedLane];
    const int size = m_noiseOptions.fftSize;
    const double fs = m_noiseOptions.laneRate();
    QVector<double> before = row.psd, after;
    for (double &p : before) p *= 1e12 / (row.gain * row.gain);
    const auto &r = m_probeResult;
    const bool current = r.ok && m_probeResultLane == m_selectedLane && !m_noiseStale;
    if (current) {
        const int available = r.originalV.size() - r.evaluationStart;
        const int count = qMin(8, available / size);
        if (count > 0) {
            before.fill(0, size / 2 + 1); after.fill(0, size / 2 + 1);
            for (int w = 0; w < count; ++w) {
                const int start = r.evaluationStart + (count == 1 ? 0 : (available-size)*w/(count-1));
                QVector<double> a(size), b(size);
                for (int i = 0; i < size; ++i) { a[i] = r.originalV[start+i] * 1e6 / row.gain; b[i] = r.backgroundUv[start+i]; }
                const auto pa = noisePowerSpectrum(a, fs), pb = noisePowerSpectrum(b, fs);
                for (int k = 0; k < before.size(); ++k) { before[k] += pa[k]/count; after[k] += pb[k]/count; }
            }
        }
    }
    QVector<double> freq(before.size()); double low = 20, high = -20;
    // Power is in µV²/Hz; plot nV/√Hz so the log axis reads 1, 10, 100 rather than stacked SI prefixes.
    auto asd = [&](QVector<double> p) {
        for (double &v : p) { v = 0.5*std::log10(qMax(1e-18,v)) + 3; low=qMin(low,v); high=qMax(high,v); }
        return p;
    };
    for (int i=0; i<freq.size(); ++i) freq[i]=i*fs/size;
    QVector<WaveformWidget::PlotSeries> curves{{asd(before),freq,m_mutedCurveColor, after.isEmpty() ? QStringLiteral("原始采集") : QStringLiteral("片段滤前")}};
    if (!after.isEmpty()) curves.append({asd(after),freq,m_curveColor,QStringLiteral("片段滤后")});
    m_psdPlot->setTitle(QStringLiteral("ADC/ELE %1 · 输入等效 ASD · 积分 %2–%3 Hz%4")
        .arg(m_selectedLane).arg(m_noiseOptions.bandLow).arg(m_noiseOptions.bandHigh)
        .arg(current && r.backgroundSource.value("normalized_background").toBool() ? QStringLiteral(" · 归一化背景") : QString()));
    m_psdPlot->setAxisLabels(QStringLiteral("频率 (Hz)"), QStringLiteral("nV/√Hz"));
    m_psdPlot->setYLog10Labels(true); m_psdPlot->setLegendVisible(true);
    m_psdPlot->setSeries(curves); m_psdPlot->setXRange(0, fs/2);
    if (!before.isEmpty()) m_psdPlot->setYRange(qMax(-2.0, low-0.2), qMax(-1.0, high+0.8));
}

void ChipDiagnosticsPanel::renderProbe() {
    if (!m_probeResult.ok || m_probeResultLane != m_selectedLane || m_noiseAcquiring || m_noiseStale) {
        if (!m_probeResult.error.isEmpty()) m_probeMessage->setText(m_probeResult.error);
        return;
    }
    const auto &r = m_probeResult; const double fs = r.config.sampleRate;
    renderSpectrum();
    const auto &background = r.backgroundSource;
    if (background.value("normalized_background").toBool()) {
        m_backgroundInfo->setText(QStringLiteral("归一化 · 目标 %1 / 实际 %2 µVrms · %3–%4 Hz · %5路")
            .arg(background.value("target_rms_uv").toDouble(), 0, 'f', 2)
            .arg(background.value("achieved_rms_uv").toDouble(), 0, 'f', 2)
            .arg(background.value("band_low_hz").toDouble()).arg(background.value("band_high_hz").toDouble())
            .arg(background.value("population_included").toInt()));
    } else m_backgroundInfo->setText(QStringLiteral("ADC%1 原始实测背景").arg(m_selectedLane));
    const bool raw = m_probeView->currentIndex() == 1;
    const bool inputAc = m_probeView->currentIndex() == 2;
    const bool showTemplate = r.config.enabled && m_showProbeTemplate->isChecked();
    double originalMean = 0;
    for (double value : r.originalV) originalMean += value;
    originalMean /= r.originalV.size();
    QVector<double> pure = (raw || inputAc) ? r.injectedInputUv : r.isolatedUv;
    if (raw) for (double &value : pure) value = originalMean + value * 1e-6 * r.config.gain;
    QVector<double> original = (raw || inputAc) ? r.originalV : r.backgroundUv;
    QVector<double> mixed = (raw || inputAc) ? r.mixedV : r.mixedUv;
    if (inputAc) {
        double dc = 0;
        for (double v : r.originalV) dc += v;
        dc /= r.originalV.size();
        for (int i = 0; i < original.size(); ++i) {
            original[i] = (original[i] - dc) * 1e6 / r.config.gain;
            mixed[i] = (mixed[i] - dc) * 1e6 / r.config.gain;
        }
    }
    QVector<double> times(original.size());
    for (int i = 0; i < times.size(); ++i) times[i] = i * 1000.0 / fs;
    const double start = qMax(0.0, r.evaluationStart * 1000.0 / fs - 5);
    const double span = m_probeWindow->currentData().toDouble();
    const double stop = span > 0 ? qMin(times.last(), start + span) : times.last();
    const int first = qBound(0, int(start * fs / 1000), int(original.size() - 1));
    const int last = qBound(first + 1, int(stop * fs / 1000) + 1, int(original.size()));
    double minimum = original[first], maximum = original[first];
    for (int i = first; i < last; ++i) {
        minimum = qMin(minimum, qMin(original[i], mixed[i])); maximum = qMax(maximum, qMax(original[i], mixed[i]));
        if (showTemplate) { minimum = qMin(minimum, pure[i]); maximum = qMax(maximum, pure[i]); }
    }
    if (!raw && !inputAc) { minimum = qMin(minimum, r.thresholdUv); maximum = qMax(maximum, 0.0); }
    const double margin = qMax(raw ? 0.0005 : 1.0, (maximum - minimum) * 0.12);
    QVector<WaveformWidget::PlotSeries> curves{{original, times, m_mutedCurveColor, {}}};
    if (r.config.enabled) curves.append({mixed, times, m_curveColor, {}});
    // Color known injection windows, not detector hits. Missed injections must
    // remain visible; background detections must not look like injected events.
    if (r.config.enabled) for (int injection : r.injectionStarts) {
        const int count = qMin(int(mixed.size()) - injection,
            qCeil(fs * r.config.widthMs / 1000) + ((!raw && !inputAc) ? qCeil(fs * 0.002) : 0));
        if (count < 2) continue;
        if (showTemplate) curves.append({pure.mid(injection, count), times.mid(injection, count), m_probeColor, {}});
        curves.append({mixed.mid(injection, count), times.mid(injection, count), m_injectionColor, {}});
    }
    if (!raw && !inputAc) curves.append({{r.thresholdUv, r.thresholdUv}, {times.first(), times.last()}, m_warnColor, {}});
    m_timePlot->setTitle(raw ? QStringLiteral("原始ADC背景 / 软件叠加后") :
        inputAc ? QStringLiteral("未滤波输入等效 AC / 软件叠加后") :
        QStringLiteral("背景 / 软件叠加 · %1–%2 Hz").arg(r.highpassHz).arg(r.lowpassHz));
    m_timePlot->setAxisLabels(QStringLiteral("时间 (ms)"), raw ? QStringLiteral("ADC (V)") : QStringLiteral("输入等效 (µV)"));
    m_timePlot->setSeries(curves); m_timePlot->setXRange(start, qMax(start + 0.1, stop)); m_timePlot->setYRange(minimum - margin, maximum + margin);
    // Legend as colour keys, not coloured words.
    auto key = [](const QColor &color, const QString &text) {
        return QStringLiteral("<span style='color:%1'>━</span> %2").arg(color.name(), text);
    };
    QStringList keys{key(m_mutedCurveColor, QStringLiteral("背景"))};
    if (r.config.enabled) keys << key(m_curveColor, QStringLiteral("叠加后")) << key(m_injectionColor, QStringLiteral("注入区间"));
    if (showTemplate) keys << key(m_probeColor, QStringLiteral("注入模板"));
    if (!raw && !inputAc) keys << key(m_warnColor, QStringLiteral("检出阈值"));
    m_detail->setText(keys.join(QStringLiteral(" &nbsp;&nbsp; ")));
    QVector<WaveformWidget::PlotSeries> snippets;
    const int snippetLength = !r.templateUv.isEmpty() ? r.templateUv.size() : r.alignedUv.isEmpty() ? 0 : r.alignedUv.first().size();
    QVector<double> relative(snippetLength);
    for (int i = 0; i < relative.size(); ++i) relative[i] = (i - r.preSamples) * 1000.0 / fs;
    double range = 1;
    QColor translucent = m_curveColor; translucent.setAlpha(95);
    for (const auto &trace : r.alignedUv) {
        snippets.append({trace, relative, translucent, {}});
        for (double value : trace) range = qMax(range, std::abs(value));
    }
    if (!r.templateUv.isEmpty()) {
        snippets.append({r.templateUv, relative, m_probeColor, {}});
        for (double value : r.templateUv) range = qMax(range, std::abs(value));
    }
    m_probePlot->setTitle(QStringLiteral("候选片段 %1 / %2%3").arg(r.alignedUv.size()).arg(r.detectedSamples.size())
        .arg(r.config.enabled ? QStringLiteral(" · 紫色为注入模板") : QStringLiteral(" · 未叠加")));
    m_probePlot->setAxisLabels(QStringLiteral("相对负峰 (ms)"), QStringLiteral("输入等效 (µV)"));
    m_probePlot->setSeries(snippets); m_probePlot->setYRange(-range * 1.15, range * 1.15);
    if (!relative.isEmpty()) m_probePlot->setXRange(relative.first(), relative.last());
    const auto value = [this](const QString &text, const QColor &color = {}) {
        return QStringLiteral("<b style='color:%1'>%2</b>").arg((color.isValid() ? color : m_textColor).name(), text);
    };
    const int injected = r.injectedPeaks.size();
    const QColor detectedColor = r.matched >= 0.9 * injected ? m_okColor : r.matched >= 0.5 * injected ? m_warnColor : m_errorColor;
    const QString sep = QStringLiteral(" &nbsp;·&nbsp; ");
    m_probeMetrics->setText(r.config.enabled
        ? QStringLiteral("检出 %1").arg(value(QStringLiteral("%1 / %2").arg(r.matched).arg(injected), detectedColor)) + sep +
          QStringLiteral("漏检 %1").arg(value(QString::number(r.missed))) + sep + QStringLiteral("额外候选 %1").arg(value(QString::number(r.extra))) + sep +
          QStringLiteral("背景重合 %1").arg(value(QString::number(r.overlaps))) + sep +
          QStringLiteral("峰值 / 噪声 %1").arg(value(QString::number(r.peakToNoise, 'f', 1) + QStringLiteral("×")))
        : QStringLiteral("软件叠加已关闭") + sep + QStringLiteral("原背景候选 %1").arg(value(QString::number(r.backgroundDetections.size()))) + sep +
          QStringLiteral("带通噪声 %1").arg(value(QString::number(r.backgroundRmsUv, 'f', 2) + QStringLiteral(" µVrms"))));
    QString verdict;
    if (!r.config.enabled) verdict = QStringLiteral("仅观察原背景");
    else if (r.clipped) verdict = QStringLiteral("量程不足 / 注入已削顶");
    else if (r.injectedPeaks.size() < 3 || r.overlaps) verdict = QStringLiteral("需核实 / 样本不足或与背景事件重合");
    else if (r.matched >= 0.9 * r.injectedPeaks.size() && r.peakToNoise >= r.config.thresholdSigma && r.extra <= 1) verdict = QStringLiteral("当前通道较易检出");
    else if (r.matched >= 0.5 * r.injectedPeaks.size()) verdict = QStringLiteral("可辨性边界 / 存在漏检或额外候选");
    else verdict = QStringLiteral("当前背景下不易检出");
    m_probeMessage->setText(QStringLiteral("%1 · 记录末尾 %2 ms%3")
        .arg(verdict).arg(original.size() * 1000.0 / fs, 0, 'f', 0)
        .arg(r.warnings.isEmpty() ? QString() : QStringLiteral(" · ") + r.warnings.first()));
    m_probeMessage->setToolTip(r.warnings.join(QStringLiteral("\n")));
    updateOverview();
}

QJsonObject ChipDiagnosticsPanel::report(bool includeNoise) const {
    QJsonArray registers, lanes;
    for (int i = 0; i < m_registers.size(); ++i) registers.append(registerReadbackJson(i, m_registers[i]));
    if (includeNoise) for (int i = 0; i < m_noise.size(); ++i) lanes.append(noiseDiagnosticJson(i, m_noise[i], m_noiseOptions.tdm));
    return {{"schema", "nl-chip-diagnostic-v1"}, {"chip_id", m_noise.isEmpty() ? m_snapshotChipId : m_noiseChipId},
            {"endpoint", m_noise.isEmpty() ? m_endpoint : m_noiseEndpoint}, {"spi_endpoint", m_endpoint}, {"noise_endpoint", m_noiseEndpoint},
            {"independent_rec_verification", m_verification}, {"recovery_pending", m_recoveryBlocked},
            {"software_spike_probe", spikeProbeJson(m_probeResult)}, {"spike_probe_lane", m_probeResultLane},
            {"spike_probe_first_lane_sample", m_probeResultLane >= 0 && m_probeResultLane < m_noise.size() ? double(m_noise[m_probeResultLane].probeFirstSample) : -1.0},
            {"spike_probe_current", m_probeResult.ok && m_probeResultLane == m_selectedLane && !m_noiseStale},
            {"spi_reply_bytes", m_scanReplyBytes}, {"stream_command", m_streamCommand},
            {"simulation", m_noise.isEmpty() ? m_simulated : m_noiseSimulated}, {"spi_simulation", m_simulated}, {"noise_simulation", m_noiseSimulated},
            {"spi_utc", m_scanTime}, {"noise_utc", m_noiseTime}, {"spi_snapshot_stale", m_stale}, {"snapshot_stale", m_noiseStale},
            {"stale_reason", m_staleReason}, {"spi_complete", m_scanComplete}, {"spi_error", m_spiError}, {"noise_error", m_noiseError},
            {"spi_passes", m_scanPasses}, {"noise_complete", m_noiseComplete}, {"error", m_resultError},
            {"qualification", "short_current_state_functional_diagnostic_not_steady_state_acceptance"},
            {"frame_rate_hz", m_noiseOptions.frameRate}, {"lane_rate_hz", m_noiseOptions.laneRate()},
            {"tdm", m_noiseOptions.tdm}, {"tdm_phase_origin", "relative_source_frame_mod4_not_absolute_electrode_calibration"},
            {"frames", double(m_frames)}, {"discontinuities", double(m_gaps)}, {"timestamp_checked", m_noiseOptions.checkTimestamp}, {"bytes_per_point", m_noiseOptions.wordBytes},{"d28_group_tag",m_noiseOptions.groupedTag20},
            {"ingress_dropped_frames", double(m_ingressDroppedFrames)},
            {"timestamp_errors", double(m_tsErrors)}, {"no_excitation_confirmed", m_noiseOptions.noExcitationConfirmed},
            {"band_low_hz", m_noiseOptions.bandLow}, {"band_high_hz", m_noiseOptions.bandHigh},
            {"fft_size", m_noiseOptions.fftSize}, {"gain_basis", "user_configured_not_SPI_verified"},
            {"noise_depends_on_spi", false},
            {"measured_noise_source", m_noiseProvenance},
            {"input_noise_limit_uv", m_noiseOptions.inputLimitUv},
            {"psd_method", "mean_removed_symmetric_hann_one_sided_V2_per_Hz_up_to_8_nonoverlapping_windows_no_notch"},
            {"adc_volts_per_code", kAdcVoltsPerCode}, {"registers", registers}, {"noise", lanes}};
}

void ChipDiagnosticsPanel::exportReport() {
    if (m_busy || m_exportWatcher.isRunning() || (m_registers.isEmpty() && m_noise.isEmpty())) return;
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("导出芯片状态报告"),
        QStringLiteral("chip_diagnostic_%1.json").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"))), QStringLiteral("JSON (*.json)"));
    if (path.isEmpty()) return;
    exportReportTo(path);
}

void ChipDiagnosticsPanel::exportReportTo(const QString &path) {
    if (m_busy || m_exportWatcher.isRunning() || path.isEmpty()) return;
    const auto metadata = report(false);
    const auto noise = m_noise; const bool tdm = m_noiseOptions.tdm;
    m_export->setEnabled(false);
    m_exportWatcher.setFuture(QtConcurrent::run([metadata, noise, tdm, path]() -> QString {
        auto data = metadata; QJsonArray lanes;
        for (int i = 0; i < noise.size(); ++i) lanes.append(noiseDiagnosticJson(i, noise[i], tdm));
        data.insert(QStringLiteral("noise"), lanes);
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) return file.errorString();
        const auto bytes = QJsonDocument(data).toJson(QJsonDocument::Compact);
        if (file.write(bytes) != bytes.size() || !file.commit()) return file.errorString();
        return {};
    }));
}

void ChipDiagnosticsPanel::saveBaseline() {
    if (!m_scanComplete || m_stale || m_chipId->text().trimmed().isEmpty()) {
        m_status->setText(QStringLiteral("保存基准需要填写芯片标识并完成当前配置读回")); return;
    }
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("保存只读配置基准"), QStringLiteral("chip_baseline.json"), QStringLiteral("JSON (*.json)"));
    if (path.isEmpty()) return;
    QJsonArray rows; for (int i = 0; i < m_registers.size(); ++i) rows.append(registerReadbackJson(i, m_registers[i]));
    QJsonObject baseline{{"schema", "nl-chip-baseline-v1"}, {"chip_id", m_chipId->text()}, {"endpoint", m_endpoint},
                         {"simulation", m_simulated}, {"utc", m_scanTime}, {"registers", rows}};
    QSaveFile file(path); const QByteArray bytes = QJsonDocument(baseline).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) { m_status->setText(file.errorString()); return; }
    m_baseline = baseline; rebuildResults(); m_status->setText(QStringLiteral("配置基准已保存（DAC bit0及CT不在校验范围）"));
}

void ChipDiagnosticsPanel::loadBaseline() {
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("加载配置基准"), {}, QStringLiteral("JSON (*.json)"));
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 12 * 1024 * 1024) { m_status->setText(QStringLiteral("基准无法读取或超过12 MiB")); return; }
    QJsonParseError error; const auto data = QJsonDocument::fromJson(file.readAll(), &error).object();
    const auto rows = data.value(QStringLiteral("registers")).toArray();
    bool valid = error.error == QJsonParseError::NoError && data.value(QStringLiteral("schema")) == QStringLiteral("nl-chip-baseline-v1") &&
        !m_chipId->text().trimmed().isEmpty() && data.value(QStringLiteral("chip_id")).toString() == m_chipId->text() &&
        data.value(QStringLiteral("endpoint")).toString() == endpoint(m_network) && rows.size() == 256 &&
        data.value(QStringLiteral("simulation")).toBool() == (m_simulationProvider && m_simulationProvider());
    for (int i = 0; valid && i < rows.size(); ++i) {
        const auto r = rows[i].toObject();
        valid = r.value(QStringLiteral("adc")).toInt(-1) == i && r.value(QStringLiteral("valid")).toBool() &&
            r.value(QStringLiteral("rec")).toInt(-1) >= 0 && r.value(QStringLiteral("rec")).toInt() <= 0xfff &&
            r.value(QStringLiteral("dac_readable_mask")).toInt() == 0xfffe &&
            r.value(QStringLiteral("dac_known")).toInt(-1) >= 0 && r.value(QStringLiteral("dac_known")).toInt() <= 0xfffe;
    }
    if (!valid) { m_status->setText(QStringLiteral("基准格式/芯片标识/地址/模拟状态不匹配，未加载")); return; }
    m_baseline = data; rebuildResults(); m_status->setText(QStringLiteral("已加载基准：%1").arg(data.value(QStringLiteral("utc")).toString()));
}

void ChipDiagnosticsPanel::setTheme(const ThemePalette &p) {
    const bool dark = p.appBg.lightness() < 128;
    m_curveColor = dark ? QColor(76, 213, 220) : QColor(0, 125, 142);
    m_probeColor = dark ? QColor(187, 157, 252) : QColor(111, 73, 172);
    m_injectionColor = dark ? QColor(255, 148, 77) : QColor(194, 79, 0);
    m_mutedCurveColor = p.textSecondary; m_mutedCurveColor.setAlpha(180);
    m_okColor = p.success; m_warnColor = p.warning; m_errorColor = p.error; m_textColor = p.textPrimary;
    auto soft = [](QColor color, double alpha) {
        return QStringLiteral("rgba(%1,%2,%3,%4)").arg(color.red()).arg(color.green()).arg(color.blue()).arg(alpha);
    };
    // Status text must stay readable on its tinted chip in both themes.
    auto readable = [dark](const QColor &color) { return (dark ? color.lighter(112) : color.darker(140)).name(); };
    QString qss = QStringLiteral(
        "QWidget#chipDiagnosticsPage, QDialog#preflightOptionsDialog { background: {appBg}; }"
        "QLabel#preflightTitle { font-size: 18px; font-weight: 600; color: {text}; background: transparent; }"
        "QLabel#preflightMeta, QLabel#metricNote { font-size: 12px; color: {text2}; background: transparent; }"
        "QLabel#preflightStatus { font-size: 12px; color: {text2}; background: transparent; padding: 0 2px; }"
        "QFrame#preflightCard { background: {card}; border: 1px solid {border}; border-radius: 8px; }"
        "QFrame#preflightCard[active=\"true\"] { border: 1px solid {primary}; }"
        "QLabel#preflightStepTitle { font-size: 13px; font-weight: 600; color: {text}; background: transparent; }"
        "QLabel#preflightStepNumber { font-size: 11px; font-weight: 600; border-radius: 10px; background: {elevated}; color: {text2}; }"
        "QLabel#preflightBadge { font-size: 12px; padding: 1px 9px; border-radius: 9px; background: {elevated}; color: {text2}; }"
        "QLabel#preflightBadge[state=\"success\"], QLabel#preflightStepNumber[state=\"success\"] { background: {okSoft}; color: {okText}; }"
        "QLabel#preflightBadge[state=\"warning\"], QLabel#preflightStepNumber[state=\"warning\"] { background: {warnSoft}; color: {warnText}; }"
        "QLabel#preflightBadge[state=\"error\"], QLabel#preflightStepNumber[state=\"error\"] { background: {errSoft}; color: {errText}; }"
        "QLabel#preflightBadge[state=\"info\"], QLabel#preflightStepNumber[state=\"info\"] { background: {primarySoft}; color: {primaryText}; }"
        "QLabel#metricHeadline { font-size: 20px; font-weight: 600; color: {text}; background: transparent; }"
        "QLabel#metricValue { font-family: 'Consolas', 'Microsoft YaHei UI'; font-size: 24px; font-weight: 600; color: {text}; background: transparent; }"
        "QLabel#metricValueSmall { font-family: 'Consolas', 'Microsoft YaHei UI'; font-size: 16px; font-weight: 600; color: {text}; background: transparent; }"
        "QFrame#preflightDivider { background: {border}; border: none; }"
        "QLabel#preflightSection { font-size: 13px; font-weight: 600; color: {text}; background: transparent; }"
        "QLabel#preflightQuality { font-size: 12px; color: {text2}; background: transparent; padding: 8px 0 2px 0; border-top: 1px solid {border}; }"
        "QListWidget#preflightAnomalies { border: none; background: transparent; font-size: 12px; color: {text}; outline: 0; }"
        "QListWidget#preflightAnomalies::item { padding: 6px 6px; margin-bottom: 4px; border: 1px solid {border}; border-radius: 6px; background: {appBg}; }"
        "QListWidget#preflightAnomalies::item:selected { background: {primarySoft}; color: {text}; border-color: {primary}; }"
        "QLabel#preflightProbeMetrics, QLabel#preflightLegend { font-size: 12px; color: {text2}; background: transparent; }"
        "QLabel#preflightEmpty { font-size: 13px; color: {text2}; background: {plotBg}; border: 1px dashed {border}; border-radius: 6px; padding: 24px; }"
        "QPushButton#preflightMore { padding-left: 0px; padding-right: 0px; }"
        "QPushButton#preflightMore::menu-indicator { image: none; width: 0px; }"
        "QToolButton#preflightInfo { border: none; background: transparent; padding: 0; }"
        "QTabWidget#preflightCharts::pane { border: none; border-top: 1px solid {border}; }"
        "QProgressBar#preflightProgress { border: none; border-radius: 2px; background: {elevated}; }"
        "QProgressBar#preflightProgress::chunk { background: {primary}; border-radius: 2px; }");
    const QList<QPair<QString, QString>> tokens{
        {QStringLiteral("{appBg}"), p.appBg.name()}, {QStringLiteral("{card}"), p.cardBg.name()}, {QStringLiteral("{elevated}"), p.cardBgElevated.name()},
        {QStringLiteral("{borderHi}"), p.textSecondary.name()}, {QStringLiteral("{border}"), p.cardBorder.name()},
        {QStringLiteral("{text2}"), p.textSecondary.name()}, {QStringLiteral("{text}"), p.textPrimary.name()},
        {QStringLiteral("{primarySoft}"), soft(p.primary, 0.16)}, {QStringLiteral("{primaryText}"), readable(p.primary)},
        {QStringLiteral("{primary}"), p.primary.name()}, {QStringLiteral("{plotBg}"), p.plotBg.name()},
        {QStringLiteral("{okSoft}"), soft(p.success, 0.15)}, {QStringLiteral("{okText}"), readable(p.success)},
        {QStringLiteral("{warnSoft}"), soft(p.warning, 0.15)}, {QStringLiteral("{warnText}"), readable(p.warning)},
        {QStringLiteral("{errSoft}"), soft(p.error, 0.15)}, {QStringLiteral("{errText}"), readable(p.error)}};
    for (const auto &token : tokens) qss.replace(token.first, token.second);
    setStyleSheet(qss);
    m_optionsDialog->setStyleSheet(qss);
    m_detail->clear();
    m_map->ok = m_okColor; m_map->warn = m_warnColor; m_map->bad = m_errorColor;
    m_map->text = p.textPrimary; m_map->muted = p.textSecondary;
    m_map->empty = dark ? QColor(0x2A, 0x2F, 0x36) : QColor(0xDD, 0xE3, 0xEA); m_map->update();
    const QMap<QString, QString> colors{{QStringLiteral("bg"), p.appBg.name()}, {QStringLiteral("plotBg"), p.plotBg.name()},
        {QStringLiteral("title"), p.textPrimary.name()}, {QStringLiteral("grid"), p.plotGrid.name()}, {QStringLiteral("minorGrid"), p.plotGrid.name()},
        {QStringLiteral("axis"), p.plotAxis.name()}, {QStringLiteral("border"), p.appBg.name()}, {QStringLiteral("wave"), m_curveColor.name()}};
    for (auto *plot : {m_distribution, m_histogram, m_timePlot, m_psdPlot, m_probePlot}) plot->setPaletteColors(colors);
    if (!m_busy) rebuildResults();
}
} // namespace ccv2
