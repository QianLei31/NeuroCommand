#include "ui/sweep_plot_panel.h"
#include "ui/compact_spin_box.h"
#include <QLocale>
#include "core/observation_group.h"
#include "ui/observation_controls.h"

#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QGridLayout>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QComboBox>
#include <QCheckBox>
#include <QPushButton>
#include <QToolButton>
#include <QSignalBlocker>
#include <QStyle>
#include <QByteArray>
#include <QtGlobal>

#include <algorithm>
#include <cmath>
#include <limits>

#include "core/network_state.h"
#include "core/channel_routing.h"
#include "core/tdm_context.h"
#include "config/config_manager.h"
#include "network/socket_receiver2.h"
#include "ui/widgets/sweep_waveform_view.h"
#include "ui/widgets/activity_map_view.h"
#include "service/session_hub.h"

namespace ccv2 {

namespace {

void setComboData(QComboBox *combo, int value)
{
    if (!combo) return;
    const int index = combo->findData(value);
    if (index >= 0) combo->setCurrentIndex(index);
}

}  // namespace

SweepPlotPanel::SweepPlotPanel(ConfigManager *cfgMgr, NetworkState *networkState, QWidget *parent)
    : QWidget(parent),
      m_cfgMgr(cfgMgr),
      m_networkState(networkState),
      m_rawQueue(std::make_shared<ThreadSafeQueue<QByteArray>>(256)),
      m_streamState(std::make_shared<RealtimeStreamState>()),
      m_stopFlag(std::make_unique<std::atomic_bool>(false)) {
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(500);
    connect(&m_saveTimer, &QTimer::timeout, this, &SweepPlotPanel::saveConfig);
    buildUi();
    loadConfig();
    connect(&m_refreshTimer, &QTimer::timeout, this, &SweepPlotPanel::refresh);
    if (m_networkState) {
        connect(m_networkState, &NetworkState::networkChanged, this,
                [this](const QString &, int, int) {
            if (m_streaming) {
                stopAcquisition();
                setStatus(QStringLiteral("状态: 网络端点已更改，请重新开始采集"), "warn");
            }
        });
    }
}

SweepPlotPanel::~SweepPlotPanel() {
    // By the time the page tree is destroyed the main window's ConfigManager
    // member is already gone; closeEvent()'s shutdown() has flushed any
    // pending save, so just make sure shutdown() can't trigger another one.
    m_saveTimer.stop();
    shutdown();
}

void SweepPlotPanel::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    auto fieldLabel = [](const QString &text) {
        auto *label = new QLabel(text);
        label->setProperty("role", "field-label");
        return label;
    };

    // === Left: continuous sweep waveform ===
    m_view = new SweepWaveformView;
    m_view->setProperty("role", "plot-area");

    auto *heading = new QHBoxLayout;
    heading->setSpacing(10);
    auto *pageTitle = new QLabel(QStringLiteral("实时 Spike"));
    pageTitle->setObjectName(QStringLiteral("monitorTitle"));
    auto *pageCaption = new QLabel(QStringLiteral("扫屏显示 · 橙色刻度为阈值越过 · ADC 侧电压"));
    pageCaption->setObjectName(QStringLiteral("monitorSource"));
    heading->addWidget(pageTitle);heading->addWidget(pageCaption);heading->addStretch(1);
    root->addLayout(heading);

    auto *mainRow = new QHBoxLayout;
    mainRow->setSpacing(10);
    auto *sideCol=addPlotSidebar(mainRow,"sweepSidePanel");

    auto *form = new QGridLayout;
    form->setHorizontalSpacing(8);
    form->setVerticalSpacing(5);
    form->setColumnStretch(1, 1);
    int r = 0;
    auto addField = [&](const QString &label, QWidget *w) {
        form->addWidget(fieldLabel(label), r, 0);
        form->addWidget(w, r, 1);
        ++r;
    };

    m_chEdit = new QLineEdit(QStringLiteral("0-7"));
    auto *focusRow = new QWidget; auto *focusLayout = new QHBoxLayout(focusRow);
    focusLayout->setContentsMargins(0,0,0,0);
    m_focusChannel = new QSpinBox; m_focusChannel->setRange(0,255); m_focusChannel->setPrefix(QStringLiteral("ADC "));
    m_focusChannel->setToolTip(QStringLiteral("当前观察通道"));
    auto *observe = plotButton(PlotTool::Pin);
    compactPlotButton(observe);observe->setAccessibleName(QStringLiteral("加入观察组"));
    observe->setToolTip(QStringLiteral("固定当前通道，不打开独立窗口"));
    auto *resetZoom = plotButton(PlotTool::ResetZoom);
    compactPlotButton(resetZoom);resetZoom->setAccessibleName(QStringLiteral("复位缩放"));
    resetZoom->setToolTip(QStringLiteral("复位框选，返回实时扫屏"));
    focusLayout->addWidget(m_focusChannel,1); focusLayout->addWidget(observe); focusLayout->addWidget(resetZoom);
    addField(QStringLiteral("联动定位"),focusRow);
    connect(observe,&QPushButton::clicked,this,[this](){emit observeChannelRequested(m_focusChannel->value(),m_tdmEnabled);});
    connect(resetZoom,&QPushButton::clicked,m_view,&SweepWaveformView::resetZoom);
    connect(m_view,&SweepWaveformView::channelPicked,this,[this](int id){
        m_focusChannel->setValue(id);
        if(m_observationGroup)m_observationGroup->focus({m_tdmEnabled?id/4:id,m_tdmEnabled?id%4:-1},m_tdmEnabled);
        else emit observeChannelRequested(id,m_tdmEnabled);
    });
    m_chEdit->setPlaceholderText(QStringLiteral("如 0-7,16,32-35"));
    m_observationSource=observationSource(this);m_observationSource->setEnabled(false);
    addField(QStringLiteral("通道来源"),m_observationSource);
    addField(QStringLiteral("本页通道"),m_chEdit);
    connect(m_chEdit,&QLineEdit::textEdited,this,[this](){
        const QSignalBlocker blocker(m_observationSource);m_observationSource->setCurrentIndex(1);
    });


    m_spanSpin = new QDoubleSpinBox;
    m_spanSpin->setRange(0.2, 30.0);
    m_spanSpin->setSingleStep(0.5);
    m_spanSpin->setValue(4.0);
    m_spanSpin->setSuffix(QStringLiteral(" s"));
    addField(QStringLiteral("时间窗"), m_spanSpin);

    m_fsSpin = new CompactDoubleSpinBox;
    m_fsSpin->setRange(1,1e9);m_fsSpin->setDecimals(6);m_fsSpin->setValue(20000);
    m_fsSpin->setReadOnly(true);m_fsSpin->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_fsSpin->setSuffix(QStringLiteral(" Hz"));
    m_fsSpin->setToolTip(QStringLiteral("数据源帧率；TDM 每槽采样率为此值的 1/4"));
    addField(QStringLiteral("数据源 Fs"),m_fsSpin);

    m_yfsSpin = new QDoubleSpinBox;
    m_yfsSpin->setRange(0.01, 1.8);
    m_yfsSpin->setDecimals(2);
    m_yfsSpin->setSingleStep(0.01);
    m_yfsSpin->setValue(0.05);
    m_yfsSpin->setSuffix(QStringLiteral(" V"));
    m_yfsSpin->setToolTip(QStringLiteral("ADC 侧电压跨度，未除以前端增益。"));
    addField(QStringLiteral("ADC 侧跨度"), m_yfsSpin);

    m_refreshSpin = new QSpinBox;
    m_refreshSpin->setRange(10, 60);
    m_refreshSpin->setValue(40);
    m_refreshSpin->setSuffix(QStringLiteral(" Hz"));
    addField(QStringLiteral("刷新"), m_refreshSpin);

    m_bandCombo = new QComboBox;
    m_bandCombo->addItem(QStringLiteral("宽带"), SpikeProcConfig::Wideband);
    m_bandCombo->addItem(QStringLiteral("Spike带"), SpikeProcConfig::SpikeBand);
    m_bandCombo->addItem(QStringLiteral("LFP带"), SpikeProcConfig::LfpBand);
    m_bandCombo->setCurrentIndex(1);
    addField(QStringLiteral("显示带"), m_bandCombo);

    m_notchCombo = new QComboBox;
    m_notchCombo->addItem(QStringLiteral("无"), 0);
    m_notchCombo->addItem(QStringLiteral("50 Hz"), 50);
    m_notchCombo->addItem(QStringLiteral("60 Hz"), 60);
    m_notchCombo->setCurrentIndex(1);
    addField(QStringLiteral("陷波"), m_notchCombo);

    m_hpSpin = new CompactDoubleSpinBox;m_hpSpin->setDecimals(3);
    m_hpSpin->setRange(50, 2000);
    m_hpSpin->setValue(250);
    m_hpSpin->setSuffix(QStringLiteral(" Hz"));
    m_hpSpin->setSingleStep(50);
    addField(QStringLiteral("高通"), m_hpSpin);

    m_spikeLpSpin = new CompactDoubleSpinBox;m_spikeLpSpin->setDecimals(3);
    m_spikeLpSpin->setRange(300, 20000);
    m_spikeLpSpin->setValue(6000);
    m_spikeLpSpin->setSuffix(QStringLiteral(" Hz"));
    m_spikeLpSpin->setSingleStep(500);
    addField(QStringLiteral("Spike低通"), m_spikeLpSpin);

    m_orderCombo = new QComboBox;
    for (int o : {2, 4, 6, 8}) {
        m_orderCombo->addItem(QStringLiteral("%1 阶").arg(o), o);
    }
    m_orderCombo->setCurrentIndex(0);  // 2nd order (safe default; ringing-free)
    m_orderCombo->setToolTip(QStringLiteral(
        "带通滤波器阶数：阶数越高，频带边沿越陡；\n"
        "但高阶在尖锐暂态上会有振铃，可能造成 spike 双计数"));
    addField(QStringLiteral("原有阶数"), m_orderCombo);
    m_filterDesign=new QComboBox;
    m_filterDesign->setObjectName("sweepFilterDesign");
    m_filterDesign->addItems({QStringLiteral("原有高通＋低通"),QStringLiteral("Open Ephys 1.0.2")});
    m_filterDesign->setToolTip(QStringLiteral("Open Ephys 模式固定为二阶原型、四极点带通；增益、参考和陷波仍是独立前级。"));
    addField(QStringLiteral("带通实现"),m_filterDesign);
    connect(m_filterDesign,&QComboBox::currentIndexChanged,this,[this](){
        m_orderCombo->setEnabled(m_filterDesign->currentIndex()==0);
        applyProcConfig();m_view->resetSweep();scheduleSaveConfig();
    });

    m_threshModeCombo = new QComboBox;
    m_threshModeCombo->addItem(QStringLiteral("RMS 倍数"), 0);
    m_threshModeCombo->addItem(QStringLiteral("绝对 mV"), 1);
    m_threshModeCombo->setToolTip(QStringLiteral("绝对阈值使用 ADC 侧 mV；Spike 留存页使用输入等效 µV。"));
    addField(QStringLiteral("阈值模式"), m_threshModeCombo);

    m_threshSpin = new QDoubleSpinBox;
    m_threshSpin->setRange(1.0, 20.0);
    m_threshSpin->setValue(4.0);
    m_threshSpin->setDecimals(1);
    addField(QStringLiteral("阈值"), m_threshSpin);

    m_polarityCombo = new QComboBox;
    m_polarityCombo->addItem(QStringLiteral("负向"), true);
    m_polarityCombo->addItem(QStringLiteral("正向"), false);
    addField(QStringLiteral("极性"), m_polarityCombo);
    sideCol->addLayout(form);


    // Global TDM state: each ADC channel is split into its two interleaved
    // electrodes, filtered separately at fs/2. Bound to the shared TdmContext
    // so it tracks pages 2/3 and replay restores.
    m_tdmCheck = new QCheckBox(QStringLiteral("TDM分组显示"));
    m_tdmCheck->setToolTip(QStringLiteral(
        "全局 TDM 相对分组：每ADC按四相拆分，每路fs/4，显示0/2或1/3。\n"
        "相对帧相位不能证明物理ELE身份；PL计数连续也可能发生芯片换相。"));
    m_tdmPhaseCombo = new QComboBox;
    m_tdmPhaseCombo->addItem(QStringLiteral("显示相位 0 / 2"), 0);
    m_tdmPhaseCombo->addItem(QStringLiteral("显示相位 1 / 3"), 1);
    m_tdmPhaseCombo->setEnabled(false);
    auto *tdmRow = new QHBoxLayout;
    tdmRow->addWidget(m_tdmCheck);
    tdmRow->addWidget(m_tdmPhaseCombo, 1);
    sideCol->addLayout(tdmRow);

    sideCol->addStretch(1);

    mainRow->addWidget(m_view, 1);
    root->addLayout(mainRow, 1);

    m_status = new QLabel(QStringLiteral("空闲"));
    m_status->setProperty("role", "page-footer");
    m_status->setProperty("state", "info");
    root->addWidget(m_status);

    connect(m_chEdit, &QLineEdit::textChanged, this, [this](const QString &) { scheduleSaveConfig(); });
    connect(m_chEdit, &QLineEdit::editingFinished, this, [this]() {
        if (!m_streaming) return;  // live channel apply (pure-view model has no start button)
        const QVector<int> chs = parseChannels(m_chEdit->text());
        if (!chs.isEmpty() && chs.size() <= 32) setDisplayChannels(chs);
    });
    connect(m_spanSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double) {
        applyViewParams();
        scheduleSaveConfig();
    });
    connect(m_yfsSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double) {
        applyViewParams();
        scheduleSaveConfig();
    });
    connect(m_refreshSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int hz) {
        if (m_refreshTimer.isActive()) m_refreshTimer.start(qMax(16, 1000 / qMax(1, hz)));
        scheduleSaveConfig();
    });

    connect(m_threshModeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        const bool absolute = m_threshModeCombo->currentData().toInt() == 1;
        const QSignalBlocker blocker(m_threshSpin);
        if (absolute) {
            m_threshSpin->setRange(-2000.0, 2000.0);
            m_threshSpin->setSuffix(QStringLiteral(" mV"));
            m_threshSpin->setValue(-50.0);
        } else {
            m_threshSpin->setRange(1.0, 20.0);
            m_threshSpin->setSuffix(QString());
            m_threshSpin->setValue(4.0);
        }
        applyProcConfig();
        scheduleSaveConfig();
    });
    connect(m_bandCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        applyProcConfig();
        if (m_view) m_view->resetSweep();
        scheduleSaveConfig();
    });
    connect(m_notchCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        applyProcConfig();
        if (m_view) m_view->resetSweep();
        scheduleSaveConfig();
    });
    connect(m_polarityCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        applyProcConfig();
        scheduleSaveConfig();
    });
    connect(m_hpSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double) {
        updateFrequencyLimits();
        applyProcConfig();
        if (m_view) m_view->resetSweep();
        scheduleSaveConfig();
    });
    connect(m_spikeLpSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double) {
        updateFrequencyLimits();
        applyProcConfig();
        if (m_view) m_view->resetSweep();
        scheduleSaveConfig();
    });
    connect(m_orderCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        applyProcConfig();
        if (m_view) m_view->resetSweep();
        scheduleSaveConfig();
    });
    connect(m_threshSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double) {
        applyProcConfig();
        scheduleSaveConfig();
    });

    // Widgets mirror the global TdmContext; the actual page reconfigure happens
    // in applyTdmState, driven by the context's changed() signal (so a change
    // from another page or a replay restore updates this page too).
    connect(m_tdmCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_hub && m_hub->tdmContext()) {
            auto *context=m_hub->tdmContext();
            {
                const QSignalBlocker guard(m_tdmCheck);
                m_tdmCheck->setChecked(context->enabled());
            }
            context->requestMode(checked);
        } else {
            applyTdmState(checked, m_tdmEvenFirst);
        }
    });
    connect(m_tdmPhaseCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        const bool evenFirst = m_tdmPhaseCombo->currentData().toInt() == 0;
        if (m_hub && m_hub->tdmContext()) {
            m_hub->tdmContext()->setPair02(evenFirst);
        } else {
            applyTdmState(m_tdmEnabled, evenFirst);
        }
    });
}

bool SweepPlotPanel::usingSharedGroup() const {
    return m_observationGroup && followsObservation(m_observationSource) && !m_observationGroup->channels().isEmpty();
}
QVector<int> SweepPlotPanel::requestedChannels() const {
    auto channels=usingSharedGroup()?m_observationGroup->adcs(m_tdmEnabled):parseChannels(m_chEdit->text());
    if(m_observationGroup && followsObservation(m_observationSource))
        channels=m_observationGroup->withFocus(channels,m_tdmEnabled,32,!usingSharedGroup());
    return channels;
}
void SweepPlotPanel::refreshObservationGroup(){
    auto adcs=requestedChannels();
    if(adcs.size()>32){
        setDisplayChannels({});
        setStatus(QStringLiteral("共享组 %1 个 ADC，实时 Spike 上限 32 个").arg(adcs.size()),"warn");
    }else if(!m_streaming && isVisible() && m_hub && m_hub->isRunning()){
        startStream();
    }else{
        setDisplayChannels(adcs);
        if(usingSharedGroup() && adcs.isEmpty())setStatus(QStringLiteral("共享组无当前模式通道"),"warn");
    }
}
void SweepPlotPanel::setObservationGroup(ObservationGroup *group){
    m_observationGroup=group;m_observationSource->setEnabled(group!=nullptr);
    connect(group,&ObservationGroup::changed,this,[this](){if(followsObservation(m_observationSource))refreshObservationGroup();});
    connect(m_observationSource,&QComboBox::currentIndexChanged,this,[this](){refreshObservationGroup();});
    if(usingSharedGroup())refreshObservationGroup();
}
void SweepPlotPanel::setDisplayChannels(const QVector<int> &chs) {
    if (!m_view) return;
    m_channels = chs;
    m_view->setChannels(displayLanes());
    if(m_observationGroup){
        const auto f=m_observationGroup->focusedChannel();
        if(f.valid() && (f.slot>=0)==m_tdmEnabled)focusChannel(f.relativeId(),m_tdmEnabled);
    }
    m_view->setSourceChannelColors();
    applyViewParams();
    applyProcConfig();
    m_view->resetSweep();
    m_lastTotal.clear();
    {
        QMutexLocker locker(&m_streamState->lock);
        m_streamState->channels = chs;     // DataSorter picks this up live (raw ADC channels)
        m_streamState->buffers.clear();
        m_streamState->totalSamples.clear();
    }
    scheduleSaveConfig();
}

int SweepPlotPanel::laneCount() const {
    return displayLanes().size();
}

double SweepPlotPanel::procSampleRate() const {
    const double fs=m_hub?m_hub->sampleRate():20000.0;
    return m_tdmEnabled ? fs / kTdmPhaseCount : fs;
}

QVector<int> SweepPlotPanel::displayLanes() const {
    if (!m_tdmEnabled) {
        return m_channels;
    }
    QVector<int> lanes;
    lanes.reserve(m_channels.size() * 2);
    for (int ch : m_channels) {
        const QPair<int, int> pair = tdmLocalElePair(m_tdmEvenFirst);
        auto relativeSlots=usingSharedGroup()?m_observationGroup->slotsFor(ch,m_tdmEvenFirst):QVector<int>{pair.first,pair.second};
        if(m_observationGroup && followsObservation(m_observationSource)){
            const auto f=m_observationGroup->focusedChannel();
            if(f.adc==ch && f.slot>=0 && !relativeSlots.contains(f.slot))relativeSlots.append(f.slot);
        }
        for(int slot:relativeSlots)lanes.push_back(ch*4+slot);
    }
    return lanes;
}

void SweepPlotPanel::applyProcConfig() {
    updateFrequencyLimits();
    SpikeProcConfig cfg;
    cfg.openEphysBandpass=m_filterDesign && m_filterDesign->currentIndex()==1;
    // Each electrode is decimated to fs/4 in TDM mode, so the filter cutoffs
    // must be designed for that rate.
    cfg.sampleRate = procSampleRate();
    cfg.band = m_bandCombo->currentData().toInt();
    cfg.notchHz = m_notchCombo->currentData().toInt();
    cfg.highpassHz = static_cast<double>(m_hpSpin->value());
    cfg.spikeLowpassHz = static_cast<double>(m_spikeLpSpin->value());
    cfg.filterOrder = m_orderCombo->currentData().toInt();
    cfg.lowpassHz = 300.0;
    cfg.negativePolarity = m_polarityCombo->currentData().toBool();
    const bool absolute = m_threshModeCombo->currentData().toInt() == 1;
    cfg.absoluteThreshold = absolute;
    if (absolute) {
        cfg.absThresholdV = (cfg.negativePolarity ? -1.0 : 1.0)
                            * std::abs(m_threshSpin->value()) / 1000.0;  // mV -> V
    } else {
        cfg.rmsMultiple = m_threshSpin->value();
    }
    if (!m_channels.isEmpty()) {
        m_proc.configure(laneCount(), cfg);
    }
    if (m_view) {
        m_view->setVoltageMid(cfg.band == SpikeProcConfig::Wideband ? 0.9 : 0.0);
    }
}

QVector<int> SweepPlotPanel::parseChannels(const QString &text) const {
    QVector<int> out;
    const QStringList parts = text.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString &partRaw : parts) {
        const QString part = partRaw.trimmed();
        if (part.isEmpty()) continue;
        const int dash = part.indexOf(QLatin1Char('-'));
        if (dash > 0) {
            bool ok1 = false, ok2 = false;
            const int a = part.left(dash).trimmed().toInt(&ok1);
            const int b = part.mid(dash + 1).trimmed().toInt(&ok2);
            if (ok1 && ok2) {
                for (int v = qMin(a, b); v <= qMax(a, b); ++v) {
                    if (v >= 0 && v < 256 && !out.contains(v)) out.push_back(v);
                }
            }
        } else {
            bool ok = false;
            const int v = part.toInt(&ok);
            if (ok && v >= 0 && v < 256 && !out.contains(v)) out.push_back(v);
        }
    }
    return out;
}

void SweepPlotPanel::applyViewParams() {
    if (!m_view) return;
    m_view->setSampleRate(procSampleRate());
    m_view->setTimeSpanSeconds(m_spanSpin->value());
    const bool wideband =
        m_bandCombo &&
        m_bandCombo->currentData().toInt() == SpikeProcConfig::Wideband;
    m_view->setVoltageMid(wideband ? 0.9 : 0.0);
    m_view->setYFullScaleVolts(m_yfsSpin->value());
}

void SweepPlotPanel::updateFrequencyLimits()
{
    if (!m_fsSpin || !m_hpSpin || !m_spikeLpSpin) return;

    const QSignalBlocker fsBlocker(m_fsSpin),hpBlocker(m_hpSpin),lpBlocker(m_spikeLpSpin);
    m_fsSpin->setValue(m_hub?m_hub->sampleRate():20000.0);
    const double upper=std::floor(procSampleRate()*0.45*1000)/1000;
    const double step=std::min(0.1,(upper-0.1)/2);
    m_hpSpin->setRange(0.1,upper-step);m_spikeLpSpin->setRange(0.1+step,upper);
    if(m_hpSpin->value()>=m_spikeLpSpin->value())m_hpSpin->setValue(std::max(.1,m_spikeLpSpin->value()-step));
}

void SweepPlotPanel::loadConfig()
{
    if (!m_cfgMgr) return;

    m_loadingConfig = true;
    const ConfigSection sweep =
        m_cfgMgr->load().value(QStringLiteral("Sweep"));
    const QSignalBlocker chBlocker(m_chEdit);
    const QSignalBlocker spanBlocker(m_spanSpin);
    const QSignalBlocker fsBlocker(m_fsSpin);
    const QSignalBlocker yBlocker(m_yfsSpin);
    const QSignalBlocker refreshBlocker(m_refreshSpin);
    const QSignalBlocker bandBlocker(m_bandCombo);
    const QSignalBlocker notchBlocker(m_notchCombo);
    const QSignalBlocker hpBlocker(m_hpSpin);
    const QSignalBlocker spikeLpBlocker(m_spikeLpSpin);
    const QSignalBlocker thresholdModeBlocker(m_threshModeCombo);
    const QSignalBlocker thresholdBlocker(m_threshSpin);
    const QSignalBlocker polarityBlocker(m_polarityCombo);

    m_chEdit->setText(sweep.value(QStringLiteral("channels"), QStringLiteral("0-7")));
    m_spanSpin->setValue(
        sweep.value(QStringLiteral("time_span"), QStringLiteral("4")).toDouble());
    m_fsSpin->setValue(
        sweep.value(QStringLiteral("sampling_rate"), QStringLiteral("20000")).toInt());
    m_yfsSpin->setValue(
        sweep.value(QStringLiteral("y_full_scale"), QStringLiteral("0.5")).toDouble());
    m_refreshSpin->setValue(
        sweep.value(QStringLiteral("refresh_hz"), QStringLiteral("40")).toInt());
    setComboData(m_bandCombo,
                 sweep.value(QStringLiteral("band"), QStringLiteral("1")).toInt());
    setComboData(m_notchCombo,
                 sweep.value(QStringLiteral("notch_hz"), QStringLiteral("50")).toInt());
    m_hpSpin->setValue(
        sweep.value(QStringLiteral("highpass_hz"), QStringLiteral("250")).toDouble());
    m_spikeLpSpin->setValue(
        sweep.value(QStringLiteral("spike_lowpass_hz"), QStringLiteral("6000")).toDouble());
    setComboData(m_orderCombo,sweep.value(QStringLiteral("filter_order"), QStringLiteral("2")).toInt());
    {const QSignalBlocker b(m_filterDesign);m_filterDesign->setCurrentIndex(sweep.value("bandpass_implementation","0").toInt()==1?1:0);}
    m_orderCombo->setEnabled(m_filterDesign->currentIndex()==0);

    const int thresholdMode =
        sweep.value(QStringLiteral("threshold_mode"), QStringLiteral("0")).toInt();
    setComboData(m_threshModeCombo, thresholdMode);
    if (thresholdMode == 1) {
        m_threshSpin->setRange(-2000.0, 2000.0);
        m_threshSpin->setSuffix(QStringLiteral(" mV"));
        m_threshSpin->setValue(
            sweep.value(QStringLiteral("threshold_value"), QStringLiteral("-50")).toDouble());
    } else {
        m_threshSpin->setRange(1.0, 20.0);
        m_threshSpin->setSuffix(QString());
        m_threshSpin->setValue(
            sweep.value(QStringLiteral("threshold_value"), QStringLiteral("4")).toDouble());
    }
    m_polarityCombo->setCurrentIndex(
        sweep.value(QStringLiteral("negative_polarity"), QStringLiteral("1")).toInt() != 0
            ? 0
            : 1);

    updateFrequencyLimits();
    m_loadingConfig = false;
    applyViewParams();
    applyProcConfig();
}

void SweepPlotPanel::scheduleSaveConfig()
{
    if (!m_cfgMgr || m_loadingConfig) return;
    m_saveTimer.start();
}

void SweepPlotPanel::saveConfig() const
{
    if (!m_cfgMgr || m_loadingConfig) return;

    ConfigMap cfg = m_cfgMgr->load();
    ConfigSection &sweep = cfg[QStringLiteral("Sweep")];
    sweep[QStringLiteral("channels")] = m_chEdit->text().trimmed();
    sweep.remove(QStringLiteral("command"));
    sweep[QStringLiteral("time_span")] = QString::number(m_spanSpin->value(), 'g', 12);
    sweep[QStringLiteral("sampling_rate")] = QString::number(m_fsSpin->value());
    sweep[QStringLiteral("y_full_scale")] = QString::number(m_yfsSpin->value(), 'g', 12);
    sweep[QStringLiteral("refresh_hz")] = QString::number(m_refreshSpin->value());
    sweep[QStringLiteral("band")] = QString::number(m_bandCombo->currentData().toInt());
    sweep[QStringLiteral("notch_hz")] = QString::number(m_notchCombo->currentData().toInt());
    sweep[QStringLiteral("highpass_hz")] = QString::number(m_hpSpin->value());
    sweep[QStringLiteral("spike_lowpass_hz")] = QString::number(m_spikeLpSpin->value());
    sweep[QStringLiteral("filter_order")] = QString::number(m_orderCombo->currentData().toInt());
    sweep["bandpass_implementation"]=QString::number(m_filterDesign->currentIndex());
    sweep[QStringLiteral("threshold_mode")] =
        QString::number(m_threshModeCombo->currentData().toInt());
    sweep[QStringLiteral("threshold_value")] =
        QString::number(m_threshSpin->value(), 'g', 12);
    sweep[QStringLiteral("negative_polarity")] =
        m_polarityCombo->currentData().toBool() ? QStringLiteral("1")
                                                : QStringLiteral("0");
    m_cfgMgr->save(cfg);
}

void SweepPlotPanel::setStatus(const QString &text, const char *state) {
    if (!m_status) return;
    QString quiet = text;
    if (quiet.startsWith(QStringLiteral("状态: "))) quiet.remove(0, 4);
    quiet.replace(QStringLiteral(" | "), QStringLiteral("  ·  "));
    m_status->setText(quiet);
    m_status->setProperty("state", state);
    m_status->style()->unpolish(m_status);
    m_status->style()->polish(m_status);
}

void SweepPlotPanel::startStream() {
    if (m_streaming) return;
    const quint64 lifecycleGeneration = ++m_lifecycleGeneration;
    if (!stopThreads()) {
        completeStopWhenReady(QStringLiteral("状态: 已停止"),
                              QStringLiteral("warn"),
                              lifecycleGeneration);
        return;
    }
    updateFrequencyLimits();
    m_channels = requestedChannels();
    if (m_channels.size()>32 || (m_channels.isEmpty() && !usingSharedGroup())) {
        setStatus(usingSharedGroup()?QStringLiteral("共享组超过实时 Spike 上限 32 个 ADC"):
                  QStringLiteral("状态: 请输入1-32个有效且不重复的通道"),"warn");
        m_channels.clear();return;
    }
    saveConfig();

    // Configure the view (lanes = raw channels, or 2x electrodes in TDM mode).
    m_view->setChannels(displayLanes());
    m_view->setSourceChannelColors();
    applyViewParams();
    applyProcConfig();
    m_view->resetSweep();

    // Reset stream state and per-channel cursors.
    m_lastTotal.clear();
    m_rxBytes = 0;
    m_parsedFrames = 0;
    m_droppedFrames = 0;
    m_stopFlag = std::make_unique<std::atomic_bool>(false);
    m_rawQueue->clear();

    const QString host = m_networkState->host();
    const int controlPort = m_networkState->port();
    const int dataPort = m_networkState->dataPort();

    // V6: the global session is started from the toolbar; the page only
    // subscribes to whatever it is serving (live or replay).
    qint64 initialFrameIndex = 0;
    if (m_hub) {
        initialFrameIndex = m_hub->addSubscriberWithFrameOrigin(m_rawQueue);
    }
    {
        QMutexLocker locker(&m_streamState->lock);
        m_streamState->channels = m_channels;
        m_streamState->buffers.clear();
        m_streamState->totalSamples.clear();
        for (int ch : m_channels) {
            m_streamState->totalSamples[ch] = initialFrameIndex;
        }
        m_streamState->droppedFrames = 0;
        m_streamState->maxSamples = 16384;
        m_streamState->metricWindowFrames = 0; // Global channel monitor owns all-channel metrics.
        m_streamState->timelineEpoch = m_hub ? m_hub->timelineEpoch() : 0;
    }

    m_sorter = new DataSorter(m_rawQueue, m_streamState, m_stopFlag.get(),
                              m_hub ? m_hub->timelineEpochCounter() : nullptr,
                              m_hub ? m_hub->referenceModeCounter() : nullptr,
                              m_hub ? m_hub->timelineFrameOriginCounter() : nullptr,
                              initialFrameIndex,
                              this);
    m_firstRefreshPending = true;
    connect(m_sorter, &DataSorter::framesParsed, this,
            [this, lifecycleGeneration](int frameCount, int) {
        if (lifecycleGeneration != m_lifecycleGeneration) return;
        m_parsedFrames += frameCount;
        if (m_firstRefreshPending && m_streaming) {
            m_firstRefreshPending = false;
            QTimer::singleShot(0, this, &SweepPlotPanel::refresh);
        }
    });
    m_sorter->start();

    m_streaming = true;
    m_refreshTimer.start(qMax(16, 1000 / qMax(1, m_refreshSpin->value())));
    setStatus(QStringLiteral("状态: 扫描采集中 %1 (控制:%2 数据:%3)")
                  .arg(host).arg(controlPort).arg(dataPort),
              "ok");
}


void SweepPlotPanel::stopStream() {
    if (!m_streaming && !m_receiver && !m_sorter) return;
    const quint64 lifecycleGeneration = ++m_lifecycleGeneration;
    if (m_refreshTimer.isActive()) m_refreshTimer.stop();
    m_streaming = false;
    m_firstRefreshPending = false;
    if (m_stopFlag) m_stopFlag->store(true);
    if (m_rawQueue) m_rawQueue->wakeAll();
    completeStopWhenReady(QStringLiteral("状态: 已停止"),
                          QStringLiteral("warn"),
                          lifecycleGeneration);
}

bool SweepPlotPanel::stopThreads() {
    if (m_hub) m_hub->removeSubscriber(m_rawQueue);
    if (m_stopFlag) m_stopFlag->store(true);
    if (m_rawQueue) m_rawQueue->wakeAll();
    bool allStopped = true;
    if (m_receiver) {
        if (!m_receiver->wait(250)) {
            m_receiver->requestInterruption();
            if (m_rawQueue) m_rawQueue->wakeAll();
            m_receiver->wait(100);
        }
        if (!m_receiver->isRunning()) {
            m_receiver->deleteLater();
            m_receiver = nullptr;
        } else {
            allStopped = false;
        }
    }
    if (m_sorter) {
        if (!m_sorter->wait(250)) {
            if (m_rawQueue) m_rawQueue->wakeAll();
            m_sorter->wait(100);
        }
        if (!m_sorter->isRunning()) {
            m_sorter->deleteLater();
            m_sorter = nullptr;
        } else {
            allStopped = false;
        }
    }
    return allStopped;
}

void SweepPlotPanel::completeStopWhenReady(const QString &finalText,
                                           const QString &state,
                                           quint64 lifecycleGeneration)
{
    if (lifecycleGeneration != m_lifecycleGeneration) return;
    const bool stopped = stopThreads();
    if (stopped) {
        setStatus(finalText, state.toLatin1().constData());
        return;
    }

    setStatus(QStringLiteral("状态: 正在停止…"), "warn");
    QTimer::singleShot(250, this, [this, finalText, state, lifecycleGeneration]() {
        completeStopWhenReady(finalText, state, lifecycleGeneration);
    });
}

void SweepPlotPanel::refresh() {
    if (!m_streaming || !m_view) return;
    if (m_hub) {
        const SessionHub::Statistics stats = m_hub->statistics();
        m_rxBytes = stats.receivedBytes;
        m_droppedFrames =
            stats.ingressDroppedFrames + stats.subscriberDroppedFrames;
        QMutexLocker locker(&m_streamState->lock);
        m_streamState->droppedFrames = static_cast<quint64>(qMax<qint64>(0, m_droppedFrames));
    }

    const int nCh = m_channels.size();
    QVector<QVector<double>> batch(nCh);
    QVector<qint64> absStart(nCh, 0);   // absolute frame index of batch[i][0]
    qint64 maxNew = 0;
    bool resetSignal=false;
    {
        QMutexLocker locker(&m_streamState->lock);
        resetSignal=m_signalRevision!=m_streamState->signalRevision;
        m_signalRevision=m_streamState->signalRevision;
        for (int i = 0; i < nCh; ++i) {
            const int ch = m_channels[i];
            auto it = m_streamState->buffers.constFind(ch);
            if (it == m_streamState->buffers.cend()) continue;
            const QQueue<double> &q = it.value();
            const qint64 total = m_streamState->totalSamples.value(ch, 0);
            const qint64 last = m_lastTotal.value(ch, 0);
            qint64 newCount = total - last;
            if (newCount < 0) newCount = 0;
            if (newCount > q.size()) newCount = q.size();
            // The read window's oldest sample is the true absolute frame index,
            // even after a clamp/clear — this is what fixes the TDM parity.
            const qint64 startIndex = total - newCount;
            if(newCount>0 && m_lastTotal.contains(ch) && startIndex!=last)resetSignal=true;
            // In TDM mode consume a multiple of four samples so the two visible ELE
            // lanes come out equal length (appendBatch advances all lanes by
            // the shortest); the odd leftover waits one refresh (~ms).
            qint64 consume = m_tdmEnabled
                                 ? newCount - (newCount % kTdmPhaseCount)
                                 : newCount;
            QVector<double> data;
            data.reserve(static_cast<int>(consume));
            const int base = q.size() - static_cast<int>(newCount);
            for (int j = 0; j < consume; ++j) {
                data.push_back(q.at(base + j));
            }
            batch[i] = data;
            absStart[i] = startIndex;
            m_lastTotal[ch] = startIndex + consume;
            maxNew = qMax(maxNew, consume);
        }
    }

    if(resetSignal){m_proc.reset();m_view->resetSweep();}
    if (maxNew > 0) {
        const int lanes = laneCount();
        QVector<QVector<double>> laneIn(lanes);
        if (m_tdmEnabled) {
            const auto ids=displayLanes();
            int lane=0;
            for(int i=0;i<nCh;++i){
                const auto &data=batch[i];
                while(lane<ids.size() && ids[lane]/4==m_channels[i]){
                    auto &out=laneIn[lane];out.reserve(data.size()/4+1);
                    const int slot=ids[lane]%4;
                    for(int k=0;k<data.size();++k)if(tdmPhaseForFrame(absStart[i]+k)==slot)out.push_back(data[k]);
                    ++lane;
                }
            }
        } else {
            laneIn = batch;
        }

        QVector<QVector<double>> dispBatch(lanes);
        QVector<QVector<bool>> flagBatch(lanes);
        for (int L = 0; L < lanes; ++L) {
            QVector<double> disp;
            QVector<bool> flags;
            m_proc.processChannel(L, laneIn[L], disp, flags);
            dispBatch[L] = disp;
            flagBatch[L] = flags;
        }
        m_view->appendBatch(dispBatch, flagBatch);
    }


    setStatus(QStringLiteral("扫描采集中  ·  已解析 %1 帧  ·  丢帧 %2")
                  .arg(QLocale().toString(qlonglong(m_parsedFrames))).arg(m_droppedFrames),
              m_droppedFrames > 0 ? "warn" : "ok");
}

void SweepPlotPanel::setWaveTheme(const QMap<QString, QString> &palette) {
    if (m_view) {m_view->setThemePalette(palette);m_view->setSourceChannelColors();}
}

void SweepPlotPanel::applyTdmState(bool enabled, bool evenFirst) {
    m_focusChannel->setRange(0,enabled ? 1023 : 255);
    m_focusChannel->setPrefix(enabled ? QStringLiteral("相对R ") : QStringLiteral("ADC "));
    m_view->setChannelPrefix(QStringLiteral("ADC"));
    m_view->setRelativeSlotLabels(enabled);
    const bool changed = (enabled != m_tdmEnabled) || (evenFirst != m_tdmEvenFirst);
    m_tdmEnabled = enabled;
    m_tdmEvenFirst = evenFirst;
    updateFrequencyLimits();
    if (m_tdmCheck) {
        const QSignalBlocker b(m_tdmCheck);
        m_tdmCheck->setChecked(enabled);
    }
    if (m_tdmPhaseCombo) {
        const QSignalBlocker b(m_tdmPhaseCombo);
        setComboData(m_tdmPhaseCombo, evenFirst ? 0 : 1);
        m_tdmPhaseCombo->setEnabled(enabled);
    }
    if (!changed) {
        return;
    }
    // Rebuild the display pipeline for the new lane layout / decimated rate.
    // Skip when no channels are selected yet — startStream builds it fresh.
    if (m_view && !m_channels.isEmpty()) {
        m_view->setChannels(displayLanes());
        m_view->setSourceChannelColors();
        applyViewParams();
        applyProcConfig();
        m_view->resetSweep();
    }
    m_proc.reset();
    // Drop buffered samples so pre-toggle data can't mix into the new mode, but
    // keep totalSamples so absolute frame numbering (TDM phase) stays intact.
    m_lastTotal.clear();
    if (m_streamState) {
        QMutexLocker locker(&m_streamState->lock);
        m_streamState->buffers.clear();
    }
}

void SweepPlotPanel::focusChannel(int id, bool tdm) {
    if (id < 0 || id >= (tdm ? 1024 : 256)) return;
    if(tdm!=m_tdmEnabled)return;
    if(isVisible() && m_observationGroup && followsObservation(m_observationSource)){
        const auto wanted=requestedChannels();
        if(wanted.size()<=32 && (m_channels!=wanted || m_view->channels()!=displayLanes()))setDisplayChannels(wanted);
    }
    m_focusChannel->setValue(id);
    m_focusChannel->setToolTip(tdm?QStringLiteral("ADC %1 · 相对槽 %2").arg(id/4).arg(id%4)
                                 :QStringLiteral("ADC %1").arg(id));
    m_view->setHighlightedChannel(displayLanes().contains(id)?id:-1);
}

void SweepPlotPanel::setSessionHub(SessionHub *hub) {
    m_hub = hub;
    if (!m_hub) return;
    updateFrequencyLimits();
    if (TdmContext *tdm = m_hub->tdmContext()) {
        applyTdmState(tdm->enabled(), tdm->pair02());
        connect(tdm,&TdmContext::changed,this,[this](bool enabled,bool pair02){
            applyTdmState(enabled,pair02);
            if(usingSharedGroup())refreshObservationGroup();
        });
    }
    connect(m_hub, &SessionHub::connectionStateChanged, this, [this](bool connected) {
        updateFrequencyLimits();
        if (!connected && m_streaming) {
            setStatus(QStringLiteral("状态: 采集连接已断开"), "warn");
        }
    });
    connect(m_hub, &SessionHub::connectionEvent, this, [this](const QString &msg) {
        if (m_streaming) setStatus(QStringLiteral("状态: %1").arg(msg), "ok");
    });
    connect(m_hub,
            &SessionHub::timelineReset,
            this,
            [this](quint64 epoch, qint64 targetFrame) {
        resetTimelineState(epoch, targetFrame);
    });
}

void SweepPlotPanel::resetTimelineState(quint64 epoch, qint64 targetFrame)
{
    // Seek barrier: sorter keeps running and drops stale chunks itself; just
    // clear the buffers, sweep canvas and spike processor state.
    if (m_rawQueue) m_rawQueue->clear();
    {
        QMutexLocker locker(&m_streamState->lock);
        m_streamState->buffers.clear();
        m_streamState->totalSamples.clear();
        for (int ch : m_streamState->channels) {
            m_streamState->totalSamples[ch] = targetFrame;
        }
        m_streamState->metrics.clear();
        m_streamState->tdmMetrics.clear();
        m_streamState->timelineEpoch = epoch;
        ++m_streamState->metricsEpoch;
    }
    m_lastTotal.clear();
    m_proc.reset();
    if (m_view) m_view->resetSweep();
    m_parsedFrames = 0;
    m_droppedFrames = 0;
    m_firstRefreshPending = m_streaming;
}

void SweepPlotPanel::onActivated() {
    if (m_hub && m_hub->isRunning() && !m_streaming) {
        startStream();
    }
}

void SweepPlotPanel::onDeactivated() {
    if (m_streaming || m_sorter) {
        stopStream();
    }
}

void SweepPlotPanel::stopAcquisition() {
    stopStream();
}

void SweepPlotPanel::shutdown() {
    ++m_lifecycleGeneration;
    m_firstRefreshPending = false;
    if (m_saveTimer.isActive()) {
        m_saveTimer.stop();
        saveConfig();
    }
    if (m_refreshTimer.isActive()) m_refreshTimer.stop();
    m_streaming = false;
    if (m_stopFlag) m_stopFlag->store(true);
    if (m_rawQueue) m_rawQueue->wakeAll();
    if (!stopThreads()) {
        if (m_receiver && m_receiver->isRunning()) {
            m_receiver->wait();
        }
        if (m_rawQueue) m_rawQueue->wakeAll();
        if (m_sorter && m_sorter->isRunning()) {
            m_sorter->wait();
        }
        stopThreads();
    }
}

}  // namespace ccv2
