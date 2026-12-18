#include "ui/realtime_plot_panel.h"

#include <QColor>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QSet>
#include <QSizePolicy>
#include <QStackedWidget>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>
#include <limits>
#include <stdexcept>

#include "core/constants.h"
#include "core/channel_routing.h"
#include "core/observation_group.h"
#include "ui/observation_controls.h"
#include "ui/channel_presentation.h"
#include "core/tdm_context.h"
#include "network/socket_receiver2.h"
#include "service/session_hub.h"
#include "ui/widgets/stack_waveform_view.h"
#include "ui/waveform_widget.h"
#include <QScrollArea>

namespace ccv2 {

namespace {

struct TdmSeries {
    QVector<double> data;
    int localEle{-1};
};

QVector<TdmSeries> splitTdmSeries(qint64 firstSampleIndex,
                                  const QVector<double> &samples,
                                  const QVector<int> &relativeSlots)
{
    QVector<TdmSeries> result;
    for(int slot:relativeSlots){
        TdmSeries part;part.localEle=slot;
        part.data.reserve(samples.size()/kTdmPhaseCount+1);
        for(qsizetype i=0;i<samples.size();++i)
            if(tdmPhaseForFrame(firstSampleIndex+i)==slot)part.data.push_back(samples[i]);
        result.append(std::move(part));
    }
    return result;
}

enum DisplaySignalMode {
    DisplayDc = 0,
    DisplayAc = 1,
    DisplayHighpass = 2,
};

enum StackYScaleMode {
    StackFixedY = 0,
    StackAdaptiveY = 1,
};

QString defaultRealtimeChannelsText()
{
    QStringList channels;
    channels.reserve(32);
    for (int i = 0; i < 32; ++i) {
        channels << QString::number(i * 8);
    }
    return channels.join(QLatin1Char(','));
}

QString channelsToText(const QVector<int> &channels)
{
    QStringList parts;
    parts.reserve(channels.size());
    for (int ch : channels) {
        parts << QString::number(ch);
    }
    return parts.join(QLatin1Char(','));
}

QVector<int> channelsFromText(const QString &text, int maximumCount)
{
    QVector<int> channels;
    const QStringList parts = text.split(QLatin1Char(','), Qt::SkipEmptyParts);
    QSet<int> unique;
    for (const QString &part : parts) {
        bool ok = false;
        const int ch = part.trimmed().toInt(&ok);
        if (!ok || ch < 0 || ch >= kChannelsTotal || unique.contains(ch)) {
            return {};
        }
        unique.insert(ch);
        channels.push_back(ch);
        if (channels.size() > maximumCount) {
            return {};
        }
    }
    return channels;
}

void setComboCurrentData(QComboBox *combo, int value)
{
    if (!combo) {
        return;
    }
    for (int i = 0; i < combo->count(); ++i) {
        if (combo->itemData(i).toInt() == value) {
            combo->setCurrentIndex(i);
            return;
        }
    }
}

int viewModeFromConfig(const QString &text)
{
    const QString t = text.trimmed().toLower();
    if (t == QStringLiteral("origin") || t == QStringLiteral("0")) {
        return 0;
    }
    return 1;
}

QString viewModeToConfig(int mode)
{
    return mode == 0 ? QStringLiteral("origin") : QStringLiteral("stack");
}

int signalModeFromConfig(const QString &text)
{
    const QString t = text.trimmed().toLower();
    if (t == QStringLiteral("ac") || t == QStringLiteral("1")) {
        return DisplayAc;
    }
    if (t == QStringLiteral("highpass") || t == QStringLiteral("hp") || t == QStringLiteral("2")) {
        return DisplayHighpass;
    }
    return DisplayDc;
}

QString signalModeToConfig(int mode)
{
    switch (mode) {
    case DisplayAc:
        return QStringLiteral("ac");
    case DisplayHighpass:
        return QStringLiteral("highpass");
    default:
        return QStringLiteral("dc");
    }
}

int stackYScaleModeFromConfig(const QString &text)
{
    const QString t = text.trimmed().toLower();
    if (t == QStringLiteral("adaptive") || t == QStringLiteral("auto") || t == QStringLiteral("1")) {
        return StackAdaptiveY;
    }
    return StackFixedY;
}

QString stackYScaleModeToConfig(int mode)
{
    return mode == StackAdaptiveY ? QStringLiteral("adaptive") : QStringLiteral("fixed");
}


QVector<double> transformDisplayData(const QVector<double> &data, int mode, double samplingRate)
{
    if (mode == DisplayDc || data.isEmpty()) {
        return data;
    }

    QVector<double> out;
    out.reserve(data.size());

    if (mode == DisplayAc) {
        double sum = 0.0;
        int count = 0;
        for (double v : data) {
            if (!std::isfinite(v)) {
                continue;
            }
            sum += v;
            ++count;
        }
        const double mean = count > 0 ? sum / static_cast<double>(count) : 0.0;
        for (double v : data) {
            out.push_back(std::isfinite(v) ? v - mean : std::numeric_limits<double>::quiet_NaN());
        }
        return out;
    }

    constexpr double cutoffHz = 300.0;
    const double fs = qMax(1.0, samplingRate);
    const double dt = 1.0 / fs;
    constexpr double pi = 3.14159265358979323846;
    const double rc = 1.0 / (2.0 * pi * cutoffHz);
    const double alpha = rc / (rc + dt);
    double yPrev = 0.0;
    double xPrev = 0.0;
    bool initialized = false;
    for (int i = 0; i < data.size(); ++i) {
        const double x = data[i];
        if (!std::isfinite(x)) {
            out.push_back(std::numeric_limits<double>::quiet_NaN());
            initialized = false;
            continue;
        }
        if (!initialized) {
            xPrev = x;
            yPrev = 0.0;
            out.push_back(0.0);
            initialized = true;
            continue;
        }
        const double y = alpha * (yPrev + x - xPrev);
        out.push_back(y);
        yPrev = y;
        xPrev = x;
    }
    return out;
}

QString displayModeSuffix(int mode)
{
    switch (mode) {
    case DisplayAc:
        return QStringLiteral("AC");
    case DisplayHighpass:
        return QStringLiteral("HP");
    default:
        return QStringLiteral("DC");
    }
}

}  // namespace

RealtimePlotPanel::RealtimePlotPanel(ConfigManager *cfgMgr,
                                                                         NetworkState *networkState,
                                                                         ChannelAddressState *channelState,
                                                                         QWidget *parent)
    : QWidget(parent),
      m_cfgMgr(cfgMgr),
            m_networkState(networkState),
            m_channelState(channelState),
      m_rawQueue(std::make_shared<ThreadSafeQueue<QByteArray>>(128)),
      m_streamState(std::make_shared<RealtimeStreamState>()),
      m_stopFlag(std::make_unique<std::atomic_bool>(false)) {
    const ConfigMap appCfg = cfgMgr->load();
    const ConfigSection net = appCfg.value(QStringLiteral("Network"));
    const ConfigSection signal = appCfg.value(QStringLiteral("Signal"));
    const ConfigSection realtime = appCfg.value(QStringLiteral("Realtime"));
    m_defaultHost = net.value(QStringLiteral("host"), QStringLiteral("localhost"));
    m_samplingRate = signal.value(QStringLiteral("sampling_rate"), QStringLiteral("20000")).toDouble();
    const int fallbackPoints = qMax(128, static_cast<int>(0.06 * qMax(1.0, m_samplingRate)));
    m_samplesPerView = qMax(128,
                            realtime.value(QStringLiteral("wave_points"),
                                           signal.value(QStringLiteral("wave_points"), QString::number(fallbackPoints)))
                                .toInt());
    m_defaultChannelsText = realtime.value(QStringLiteral("channels"), defaultRealtimeChannelsText()).trimmed();
    m_defaultRefreshHz = qBound(1,
                                realtime.value(QStringLiteral("refresh_hz"),
                                               signal.value(QStringLiteral("refresh_hz"), QStringLiteral("10")))
                                    .toInt(),
                                60);
    m_defaultViewMode = viewModeFromConfig(realtime.value(QStringLiteral("view_mode"), QStringLiteral("stack")));
    m_defaultSignalMode = signalModeFromConfig(realtime.value(QStringLiteral("signal_mode"), QStringLiteral("dc")));
    m_defaultRefMode = realtime.value(QStringLiteral("reference_mode"), QStringLiteral("0")).toInt();
    m_defaultStackYScaleMode =
        stackYScaleModeFromConfig(realtime.value(QStringLiteral("stack_y_mode"), QStringLiteral("fixed")));
    // TDM state is global ([Session] via SessionHub's TdmContext); the
    // controls are synced from it in setSessionHub.

    QVector<int> defaultChannels = channelsFromText(m_defaultChannelsText, 32);
    if (defaultChannels.isEmpty()) {
        defaultChannels = channelsFromText(defaultRealtimeChannelsText(), 32);
        m_defaultChannelsText = channelsToText(defaultChannels);
    } else {
        m_defaultChannelsText = channelsToText(defaultChannels);
    }

    m_streamState->channels = defaultChannels;
    for (int ch : defaultChannels) {
        m_streamState->buffers[ch] = QQueue<double>();
        m_streamState->totalSamples[ch] = 0;
    }

    buildUi(defaultChannels,realtime.value("display_settings_open","0")=="1");
    applyViewLengthInternal(false);

    connect(m_networkState, &NetworkState::endpointChanged, this, &RealtimePlotPanel::onNetworkChanged);
    connect(m_networkState, &NetworkState::dataPortChanged, this, [this](int) {
        onNetworkChanged(m_networkState->host(), m_networkState->port());
    });
    onNetworkChanged(m_networkState->host(), m_networkState->port());

    connect(&m_refreshTimer, &QTimer::timeout, this, &RealtimePlotPanel::refresh);

    m_saveDebounceTimer.setSingleShot(true);
    m_saveDebounceTimer.setInterval(500);
    connect(&m_saveDebounceTimer, &QTimer::timeout, this, [this]() { saveRealtimeConfig(); });
}

void RealtimePlotPanel::scheduleSaveRealtimeConfig() {
    m_saveDebounceTimer.start();
}

void RealtimePlotPanel::buildUi(const QVector<int> &defaultChannels,bool settingsOpen) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 10, 14, 7);
    root->setSpacing(8);

    auto fieldLabel = [](const QString &text) {
        auto *label = new QLabel(text);
        label->setProperty("role", "field-label");
        return label;
    };

    // ---- Control widgets (creation) ----
    m_rtChEdit = new QLineEdit;
    m_viewModeCombo = new QComboBox;
    m_viewModeCombo->addItem(QStringLiteral("分格"), 0);
    m_viewModeCombo->addItem(QStringLiteral("分行"), 1);
    setComboCurrentData(m_viewModeCombo, m_defaultViewMode);
    m_signalModeCombo = new QComboBox;
    m_signalModeCombo->addItem(QStringLiteral("DC"), DisplayDc);
    m_signalModeCombo->addItem(QStringLiteral("AC"), DisplayAc);
    m_signalModeCombo->addItem(QStringLiteral("高通"), DisplayHighpass);
    setComboCurrentData(m_signalModeCombo, m_defaultSignalMode);
    m_refModeCombo = new QComboBox;
    m_refModeCombo->addItem(QStringLiteral("无"), 0);
    m_refModeCombo->addItem(QStringLiteral("共平均 (CAR)"), 1);
    m_refModeCombo->addItem(QStringLiteral("中值"), 2);
    m_refModeCombo->setToolTip(QStringLiteral(
        "软件参考（全局）：逐帧对所有通道减去共模，\n"
        "抑制阵列共模噪声。对实时波形与实时spike页生效。"));
    setComboCurrentData(m_refModeCombo, m_defaultRefMode);
    m_stackYScaleCombo = new QComboBox;
    m_stackYScaleCombo->addItem(QStringLiteral("固定Y"), StackFixedY);
    m_stackYScaleCombo->addItem(QStringLiteral("自适应Y"), StackAdaptiveY);
    setComboCurrentData(m_stackYScaleCombo, m_defaultStackYScaleMode);

    QStringList chs;
    for (int ch : defaultChannels) {
        chs << QString::number(ch);
    }
    m_rtChEdit->setText(m_defaultChannelsText.isEmpty() ? chs.join(',') : m_defaultChannelsText);

    m_btnApply = new QPushButton(QStringLiteral("应用通道"));
    m_btnGetAddrRt = new QPushButton(QStringLiteral("从通道图载入"));
    m_btnApply->setProperty("variant", "primary");
    m_btnGetAddrRt->setProperty("variant", "secondary");

    m_tdmCheckbox = new QCheckBox(QStringLiteral("TDM分组显示"));
    m_tdmCheckbox->setToolTip(QStringLiteral(
        "全局 TDM 状态：与分析器/实时Spike页联动，\n随录制写入 session.json，回放时自动恢复。"));
    m_tdmPhaseCombo = new QComboBox;
    m_tdmPhaseCombo->addItem(QStringLiteral("显示相位 0 / 2"), 0);
    m_tdmPhaseCombo->addItem(QStringLiteral("显示相位 1 / 3"), 1);
    m_tdmCheckbox->setChecked(false);
    m_tdmPhaseCombo->setEnabled(false);

    m_rtPointsSpin = new QSpinBox;
    m_rtPointsSpin->setRange(128, 200000);
    m_rtPointsSpin->setSingleStep(128);
    m_rtPointsSpin->setValue(m_samplesPerView);
    m_refreshHzSpin = new QSpinBox;
    m_refreshHzSpin->setRange(1, 60);
    m_refreshHzSpin->setSuffix(QStringLiteral(" Hz"));
    m_refreshHzSpin->setValue(m_defaultRefreshHz);
    auto *heading=new QHBoxLayout;
    heading->setSpacing(9);
    m_sourceTitle=new QLabel(QStringLiteral("本页通道"));m_sourceTitle->setObjectName("monitorTitle");
    m_laneCount=new QLabel(QStringLiteral("%1 路").arg(defaultChannels.size()));m_laneCount->setProperty("role","caption");
    m_settingsButton=new QToolButton;
    m_settingsButton->setObjectName("monitorSettings");
    m_settingsButton->setText(QStringLiteral("显示设置"));
    m_settingsButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_settingsButton->setIcon(style()->standardIcon(QStyle::SP_FileDialogDetailedView));
    m_settingsButton->setToolTip(QStringLiteral("展开或收起波形参数"));
    m_settingsButton->setCheckable(true);m_settingsButton->setChecked(settingsOpen);
    heading->addWidget(m_sourceTitle);heading->addWidget(m_laneCount);heading->addStretch();
    heading->addWidget(m_settingsButton);root->addLayout(heading);
    m_rtTimeHint = new QLabel;
    m_rtTimeHint->setProperty("role", "caption");
    m_rtTimeHint->setWordWrap(true);
    m_rtTimeHint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_btnApplyAxis = new QPushButton(QStringLiteral("应用X轴"));
    m_btnApplyAxis->setProperty("variant", "secondary");

    m_rtStatus = new QLabel(QStringLiteral("状态: 空闲"));
    m_rtStatus->setProperty("role", "status-line");
    m_rtStatus->setProperty("state", "info");
    m_rtStatus->setWordWrap(true);
    m_rtStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto *mainRow = new QHBoxLayout;
    mainRow->setSpacing(10);
    QScrollArea *settingsPane=nullptr;
    auto *sideCol=addPlotSidebar(mainRow,"realtimeSidePanel",&settingsPane);
    settingsPane->setVisible(settingsOpen);
    connect(m_settingsButton,&QToolButton::toggled,settingsPane,&QWidget::setVisible);
    connect(m_settingsButton,&QToolButton::toggled,this,[this](){updateFooter();scheduleSaveRealtimeConfig();});

    auto *form = new QGridLayout;
    form->setHorizontalSpacing(8);
    form->setVerticalSpacing(5);
    form->setColumnStretch(1, 1);
    int fr = 0;
    auto addField = [&](const QString &label, QWidget *w) {
        form->addWidget(fieldLabel(label), fr, 0);
        form->addWidget(w, fr, 1);
        ++fr;
    };
    m_observationSource=observationSource(this);m_observationSource->setEnabled(false);
    addField(QStringLiteral("通道来源"),m_observationSource);
    addField(QStringLiteral("本页通道"), m_rtChEdit);
    addField(QStringLiteral("显示"), m_viewModeCombo);
    addField(QStringLiteral("信号"), m_signalModeCombo);
    addField(QStringLiteral("参考"), m_refModeCombo);
    addField(QStringLiteral("波形点数"), m_rtPointsSpin);
    addField(QStringLiteral("刷新"), m_refreshHzSpin);
    addField(QStringLiteral("分行量程"), m_stackYScaleCombo);
    addField(QStringLiteral("TDM相位"), m_tdmPhaseCombo);
    sideCol->addLayout(form);
    sideCol->addWidget(m_tdmCheckbox);

    auto *chBtnRow = new QHBoxLayout;
    chBtnRow->setSpacing(6);
    chBtnRow->addWidget(m_btnApply);
    chBtnRow->addWidget(m_btnGetAddrRt);
    chBtnRow->addWidget(m_btnApplyAxis);
    sideCol->addLayout(chBtnRow);

    // V6: session run/stop lives on the global toolbar; this page is a pure
    // view driven by SessionHub state (startStream/stopStream slots).
    root->addWidget(m_rtTimeHint);

    connect(m_btnApply, &QPushButton::clicked, this, &RealtimePlotPanel::applyChannels);
    connect(m_btnApplyAxis, &QPushButton::clicked, this, &RealtimePlotPanel::applyViewLength);
    connect(m_btnGetAddrRt, &QPushButton::clicked, this, &RealtimePlotPanel::onGetChannelAddress);
    connect(m_viewModeCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (m_plotModeStack) {
            m_plotModeStack->setCurrentIndex(index == 1 ? 1 : 0);
        }
        if (applyChannelsInternal(true)) {
            scheduleSaveRealtimeConfig();
        }
        refresh();
    });
    connect(m_signalModeCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        updateStackYScale();
        updateTimeHint();
        scheduleSaveRealtimeConfig();
        refresh();
    });
    connect(m_refModeCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        // Global software reference — takes effect immediately for all sorters.
        if (m_hub) m_hub->setReferenceMode(m_refModeCombo->currentData().toInt());
        updateTimeHint();
        scheduleSaveRealtimeConfig();
    });
    connect(m_stackYScaleCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        updateStackYScale();
        updateTimeHint();
        scheduleSaveRealtimeConfig();
        refresh();
    });
    connect(m_refreshHzSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) {
        if (m_refreshTimer.isActive()) {
            m_refreshTimer.start(refreshIntervalMs());
        }
        updateTimeHint();
        scheduleSaveRealtimeConfig();
    });
    // The widgets are mirrors of the global TdmContext: user edits go to the
    // context, and applyTdmState (driven by the context's changed signal)
    // performs the actual page update — also when the change came from
    // another page or a replay restore.
    connect(m_tdmCheckbox, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_hub && m_hub->tdmContext()) {
            auto *context=m_hub->tdmContext();
            {
                const QSignalBlocker guard(m_tdmCheckbox);
                m_tdmCheckbox->setChecked(context->enabled());
            }
            context->requestMode(checked);
            return;
        }
        applyTdmState(checked,
                      !m_tdmPhaseCombo || m_tdmPhaseCombo->currentData().toInt() == 0);
    });
    connect(m_tdmPhaseCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        const bool evenFirst = !m_tdmPhaseCombo || m_tdmPhaseCombo->currentData().toInt() == 0;
        if (m_hub && m_hub->tdmContext()) {
            m_hub->tdmContext()->setPair02(evenFirst);
            return;
        }
        applyTdmState(m_tdmCheckbox && m_tdmCheckbox->isChecked(), evenFirst);
    });

    m_plotModeStack = new QStackedWidget;

    auto *gridW = new QWidget;
    gridW->setProperty("role", "plot-area");
    auto *grid = new QGridLayout(gridW);
    grid->setContentsMargins(10, 10, 10, 10);
    grid->setSpacing(8);

    m_waveWidgets.clear();
    for (int i = 0; i < 32; ++i) {
        auto *w = new WaveformWidget(i < defaultChannels.size() ? QStringLiteral("CH %1").arg(defaultChannels[i])
                                                                : QStringLiteral("CH --"));
        w->setAxisLabels(QStringLiteral("时间 (s)"), QStringLiteral("电压 (V)"));
        m_waveWidgets.push_back(w);
        grid->addWidget(w, i / 4, i % 4);
    }

    auto *stackW = new QWidget;
    stackW->setObjectName("monitorStack");
    auto *stackLayout = new QHBoxLayout(stackW);
    stackLayout->setContentsMargins(0,0,0,0);
    stackLayout->setSpacing(8);
    m_stackLeftView = new StackWaveformView(stackW);
    m_stackRightView = new StackWaveformView(stackW);
    m_stackLeftView->setPlaceholderText(QStringLiteral("等待波形数据"));
    m_stackRightView->hide();
    stackLayout->addWidget(m_stackLeftView, 1);
    stackLayout->addWidget(m_stackRightView, 1);

    auto *gridScroll=new QScrollArea;
    gridScroll->setFrameShape(QFrame::NoFrame);
    gridScroll->setWidgetResizable(true);
    gridScroll->setWidget(gridW);
    m_plotModeStack->addWidget(gridScroll);
    m_plotModeStack->addWidget(stackW);
    m_plotModeStack->setCurrentIndex(m_defaultViewMode == 1 ? 1 : 0);

    sideCol->addStretch(1);
    updateStackYScale();

    mainRow->addWidget(m_plotModeStack, 1);
    root->addLayout(mainRow, 1);
    m_rtStatus->setObjectName("monitorDetailStatus");
    root->addWidget(m_rtStatus);
    auto *footer=new QHBoxLayout;
    m_frameLabel=new QLabel;m_frameLabel->setObjectName("monitorSource");
    m_lossLabel=new QLabel;m_lossLabel->setObjectName("monitorLoss");m_lossLabel->setWordWrap(true);
    m_lossLabel->setAlignment(Qt::AlignRight|Qt::AlignVCenter);
    footer->addWidget(m_frameLabel);footer->addWidget(m_lossLabel,1);
    root->addLayout(footer);
    updateFooter();
}

bool RealtimePlotPanel::usingSharedGroup() const {
    return m_observationGroup && followsObservation(m_observationSource) && !m_observationGroup->channels().isEmpty();
}
QVector<int> RealtimePlotPanel::observationSlots(int adc,bool pair02) const {
    const auto pair=tdmLocalElePair(pair02);
    QVector<int> result=usingSharedGroup()?m_observationGroup->slotsFor(adc,pair02):QVector<int>{pair.first,pair.second};
    if(m_observationGroup && m_hasPreviewSlot && followsObservation(m_observationSource)){
        const auto f=m_observationGroup->focusedChannel();
        if(f.adc==adc && f.slot>=0 && !result.contains(f.slot)) {
            if(!usingSharedGroup()) result.last()=f.slot;
            else result.append(f.slot);
        }
    }
    return result;
}
void RealtimePlotPanel::selectLocalChannels(){
    const QSignalBlocker b(m_observationSource);m_observationSource->setCurrentIndex(1);
}
void RealtimePlotPanel::setObservationGroup(ObservationGroup *group){
    m_observationGroup=group;m_observationSource->setEnabled(group!=nullptr);
    auto refreshSelection=[this](){
        if(m_streaming){if(applyChannelsInternal(true))refresh();}
        else if(isVisible() && m_hub && m_hub->isRunning())startStream();
        else applyChannelsInternal();
    };
    connect(m_observationSource,&QComboBox::currentIndexChanged,this,refreshSelection);
    connect(group,&ObservationGroup::focused,this,[this](int id,bool tdm){
        m_focusRelative=id;m_focusIsTdm=tdm;
        if(followsObservation(m_observationSource) && isVisible() && m_tdmCheckbox->isChecked()==tdm){
            if(!applyChannelsInternal(true))return;
        }
        refresh();
    });
    connect(group,&ObservationGroup::changed,this,[this,refreshSelection](){
        if(followsObservation(m_observationSource))refreshSelection();
    });
    refreshSelection();
}
QVector<int> RealtimePlotPanel::parseChannels() const {
    const bool tdm=m_tdmCheckbox->isChecked();
    if(usingSharedGroup()){
        const auto fixed=m_observationGroup->adcs(tdm);
        return m_hasPreviewSlot?m_observationGroup->withFocus(fixed,tdm,32,false):fixed;
    }
    QVector<int> chs;
    const QStringList parts = m_rtChEdit->text().split(',', Qt::SkipEmptyParts);
    for (const QString &p : parts) {
        bool ok = false;
        const int channel = p.trimmed().toInt(&ok);
        if (!ok) {
            throw std::runtime_error("通道必须是0-255之间的整数");
        }
        chs.push_back(channel);
    }

    if (chs.size() < 1 || chs.size() > 32) {
        throw std::runtime_error("需要选择1-32个通道");
    }

    QSet<int> unique;
    for (int ch : chs) {
        if (ch < 0 || ch >= kChannelsTotal) {
            throw std::runtime_error("通道范围必须是0-255");
        }
        unique.insert(ch);
    }
    if (unique.size() != chs.size()) {
        throw std::runtime_error("通道不能重复");
    }
    return m_observationGroup && followsObservation(m_observationSource) ? m_observationGroup->withFocus(chs,tdm,tdm?16:32,true) : chs;
}

bool RealtimePlotPanel::stackMode() const
{
    return m_viewModeCombo && m_viewModeCombo->currentData().toInt() == 1;
}

int RealtimePlotPanel::displaySignalMode() const
{
    return m_signalModeCombo ? m_signalModeCombo->currentData().toInt() : DisplayDc;
}

int RealtimePlotPanel::stackYScaleMode() const
{
    return m_stackYScaleCombo
               ? m_stackYScaleCombo->currentData().toInt()
               : m_defaultStackYScaleMode;
}

void RealtimePlotPanel::updateStackYScale()
{
    const auto mode = stackYScaleMode() == StackAdaptiveY
                          ? StackWaveformView::AdaptiveYScale
                          : StackWaveformView::FixedYScale;
    const bool dc = displaySignalMode() == DisplayDc;
    const double minimum = dc ? 0.0 : -0.1;
    const double maximum = dc ? 1.8 : 0.1;
    for (StackWaveformView *view : {m_stackLeftView, m_stackRightView}) {
        if (!view) {
            continue;
        }
        view->setYScaleMode(mode);
        view->setFixedYRange(minimum, maximum);
    }
}

QVector<int> RealtimePlotPanel::effectiveChannelsForMode(const QVector<int> &channels) const
{
    const bool tdmMode = m_tdmCheckbox && m_tdmCheckbox->isChecked();
    if (!usingSharedGroup() && tdmMode && channels.size() > 16) {
        return channels.mid(0, 16);
    }
    return channels;
}

void RealtimePlotPanel::applyChannels() {
    selectLocalChannels();
    if (applyChannelsInternal()) {
        scheduleSaveRealtimeConfig();
        if (m_streaming) {
            startStream();
        }
    }
}

bool RealtimePlotPanel::applyChannelsInternal(bool retainCommon) {
    const bool tdm=m_tdmCheckbox->isChecked(), pair02=m_tdmPhaseCombo->currentData().toInt()==0;
    int pinned=0;
    if(usingSharedGroup()){
        for(int adc:m_observationGroup->adcs(tdm))pinned+=tdm?m_observationGroup->slotsFor(adc,pair02).size():1;
    }
    m_hasPreviewSlot=pinned<32;
    QVector<int> chs;
    try {
        chs = parseChannels();
    } catch (const std::exception &exc) {
        QMessageBox::warning(this, QStringLiteral("通道错误"), QString::fromUtf8(exc.what()));
        return false;
    }
    auto effectiveChannels = effectiveChannelsForMode(chs);
    int sharedCount=0;
    if(usingSharedGroup())for(int adc:effectiveChannels)sharedCount+=tdm?observationSlots(adc,pair02).size():1;
    const bool overLimit=sharedCount>32;
    if(overLimit)effectiveChannels.clear();
    {
        const bool tdmMode = m_tdmCheckbox && m_tdmCheckbox->isChecked();
        const int rawSamplesPerView = tdmMode ? m_samplesPerView * kTdmPhaseCount : m_samplesPerView;
        QMutexLocker locker(&m_streamState->lock);
        const auto previous=m_streamState->channels;
        m_streamState->channels = effectiveChannels;
        m_streamState->maxSamples = rawSamplesPerView;
        if(!retainCommon){
            m_streamState->buffers.clear();m_streamState->totalSamples.clear();
        } else {
            for(int adc:previous)if(!effectiveChannels.contains(adc)){
                m_streamState->buffers.remove(adc);m_streamState->totalSamples.remove(adc);
            }
        }
        const qint64 initialFrameIndex = m_hub ? m_hub->currentFrameIndex() : 0;
        for (int ch : effectiveChannels) {
            if(retainCommon && previous.contains(ch))continue;
            m_streamState->buffers[ch] = QQueue<double>();
            m_streamState->totalSamples[ch] = initialFrameIndex;
        }
    }

    for (int i = 0; i < effectiveChannels.size(); ++i) {
        m_waveWidgets[i]->setTitle(QStringLiteral("CH %1").arg(effectiveChannels[i]));
        m_waveWidgets[i]->show();
    }
    for (int i = effectiveChannels.size(); i < m_waveWidgets.size(); ++i) {
        m_waveWidgets[i]->setData({});
        m_waveWidgets[i]->hide();
    }
    if (!retainCommon || effectiveChannels.isEmpty()) {
        m_stackLeftView->setTraces({});
        m_stackRightView->setTraces({});
        m_stackRightView->hide();
    }

    const bool tdmMode = m_tdmCheckbox && m_tdmCheckbox->isChecked();
    const int outputCount = usingSharedGroup()?sharedCount:(tdmMode ? effectiveChannels.size()*2 : effectiveChannels.size());
    m_sourceTitle->setText(usingSharedGroup()?QStringLiteral("共享观察组"):QStringLiteral("本页通道"));
    QString countText=QStringLiteral("%1 路").arg(overLimit?0:outputCount);
    if(!m_hasPreviewSlot && !overLimit && m_observationGroup){
        const auto f=m_observationGroup->focusedChannel();
        if(f.valid() && (f.slot>=0)==tdm && (!effectiveChannels.contains(f.adc) ||
            (tdm && !m_observationGroup->slotsFor(f.adc,pair02).contains(f.slot))))
            countText+=QStringLiteral(" · 焦点未绘制");
    }
    m_laneCount->setText(countText);
    updateTimeHint();
    if(usingSharedGroup() && (effectiveChannels.isEmpty() || overLimit)){
        setMonitorStatus(overLimit?QStringLiteral("共享组 %1 路，实时波形上限 32 路").arg(sharedCount)
                                           :QStringLiteral("共享组无当前模式通道"),"warn");
        return false;
    }
    const bool truncated = effectiveChannels.size() != chs.size();
    setMonitorStatus(
                  QStringLiteral("状态: 通道已更新 | %1%2 | 输出 %3 条")
                      .arg(tdmMode ? QStringLiteral("TDM ADC ") : QStringLiteral("CH "))
                      .arg(effectiveChannels.size())
                      .arg(outputCount)
                      + (truncated ? QStringLiteral(" | 已取前16个ADC") : QString()),
                  truncated ? "warn" : "ok");
    return true;
}


void RealtimePlotPanel::applyViewLength() {
    if (applyViewLengthInternal(true)) {
        scheduleSaveRealtimeConfig();
    }
}

bool RealtimePlotPanel::applyViewLengthInternal(bool showMessage) {
    if (!m_rtPointsSpin) {
        return true;
    }

    m_samplesPerView = qMax(128, m_rtPointsSpin->value());
    const bool tdmMode = m_tdmCheckbox && m_tdmCheckbox->isChecked();
    const int rawSamplesPerView = tdmMode ? m_samplesPerView * kTdmPhaseCount : m_samplesPerView;
    {
        QMutexLocker locker(&m_streamState->lock);
        m_streamState->maxSamples = rawSamplesPerView;
        for (int ch : m_streamState->channels) {
            QQueue<double> old = m_streamState->buffers.value(ch);
            while (old.size() > rawSamplesPerView) {
                old.dequeue();
            }
            m_streamState->buffers[ch] = old;
        }
    }

    const double effectiveSamplingRate = tdmMode ? m_samplingRate / kTdmPhaseCount : m_samplingRate;
    const double seconds = static_cast<double>(m_samplesPerView - 1) / qMax(1.0, effectiveSamplingRate);
    for (WaveformWidget *w : m_waveWidgets) {
        w->setXRange(0.0, seconds);
        w->setYRange(0.0, 1.8);
    }
    if (m_stackLeftView) {
        m_stackLeftView->setTimeWindow(m_samplesPerView,effectiveSamplingRate);
    }
    if (m_stackRightView) {
        m_stackRightView->setTimeWindow(m_samplesPerView,effectiveSamplingRate);
    }

    if (m_refreshTimer.isActive()) {
        m_refreshTimer.start(refreshIntervalMs());
    }
    updateTimeHint();
    if (showMessage && m_rtStatus) {
        setMonitorStatus(QStringLiteral("状态: X轴长度已更新"), "ok");
    }
    return true;
}

int RealtimePlotPanel::refreshIntervalMs() const {
    const int hz = m_refreshHzSpin ? qMax(1, m_refreshHzSpin->value()) : 10;
    int effectiveHz = hz;
    int channelCount = 32;
    if (m_streamState) {
        QMutexLocker locker(&m_streamState->lock);
        channelCount = m_streamState->channels.size();
    }
    const bool tdm=m_tdmCheckbox && m_tdmCheckbox->isChecked();
    const int visibleOutputs=tdm && usingSharedGroup()
        ? qMin(32,channelCount*4)
        : qMin(32,channelCount*(tdm?2:1));
    const qint64 totalPoints = static_cast<qint64>(qMax(1, visibleOutputs)) * qMax(1, m_samplesPerView);
    if (totalPoints > 2'000'000) {
        effectiveHz = qMin(effectiveHz, 1);
    } else if (totalPoints > 500'000) {
        effectiveHz = qMin(effectiveHz, 2);
    } else if (totalPoints > 100'000) {
        effectiveHz = qMin(effectiveHz, 10);
    }
    return qMax(16, 1000 / qMax(1, effectiveHz));
}

void RealtimePlotPanel::updateTimeHint() {
    if (!m_rtTimeHint) {
        return;
    }
    const bool tdmMode = m_tdmCheckbox && m_tdmCheckbox->isChecked();
    const double effectiveSamplingRate = tdmMode ? m_samplingRate / kTdmPhaseCount : m_samplingRate;
    const double ms=(m_samplesPerView-1)*1000./qMax(1.,effectiveSamplingRate);
    const bool dc=displaySignalMode()==DisplayDc;
    const bool adaptive=stackMode()?stackYScaleMode()==StackAdaptiveY:!dc;
    const auto scale=adaptive?QStringLiteral("各路自适应量程")
                             :(dc?QStringLiteral("固定量程 0 至 1.8 V"):QStringLiteral("固定量程 −0.1 至 0.1 V"));
    const QString rate=effectiveSamplingRate>=1000
        ?QStringLiteral("%1 kS/s").arg(effectiveSamplingRate/1000,0,'g',6)
        :QStringLiteral("%1 S/s").arg(effectiveSamplingRate,0,'g',6);
    m_rtTimeHint->setText(QStringLiteral("%1    ·    %2 / 路    ·    %3 ms    ·    %4    ·    参考：%5")
        .arg(displayModeSuffix(displaySignalMode()),rate).arg(ms,0,'g',5).arg(scale,m_refModeCombo->currentText()));
}

void RealtimePlotPanel::setMonitorStatus(const QString &text,const char *state) {
    m_rtStatus->setText(text);
    if(m_rtStatus->property("state")!=state){
        m_rtStatus->setProperty("state",state);
        m_rtStatus->style()->unpolish(m_rtStatus);m_rtStatus->style()->polish(m_rtStatus);
    }
    m_rtStatus->setVisible(m_settingsButton->isChecked() || qstrcmp(state,"warn")==0 || qstrcmp(state,"error")==0);
}

void RealtimePlotPanel::updateFooter() {
    const auto state=m_rtStatus->property("state").toString();
    m_rtStatus->setVisible(m_settingsButton->isChecked() || state=="warn" || state=="error");
    QString source=QStringLiteral("采集待机");
    if(m_hub){
        switch(m_hub->state()){
        case SessionHub::State::Live: source=QStringLiteral("实时接收");break;
        case SessionHub::State::ConnectingLive: source=QStringLiteral("正在连接");break;
        case SessionHub::State::ReplayReady: source=QStringLiteral("回放就绪");break;
        case SessionHub::State::ReplayPlaying: source=QStringLiteral("正在回放");break;
        case SessionHub::State::ReplayPaused: source=QStringLiteral("回放已暂停");break;
        case SessionHub::State::Stopping: source=QStringLiteral("正在停止");break;
        case SessionHub::State::Error: source=QStringLiteral("会话异常");break;
        default:break;
        }
        if(m_hub->isRunning())source+=QStringLiteral("   /   源帧 %1").arg(QLocale().toString(m_hub->currentFrameIndex()));
        const auto s=m_hub->statistics();
        m_rxBytes=s.receivedBytes;m_droppedFrames=s.ingressDroppedFrames+s.subscriberDroppedFrames;
        m_lossLabel->setText(QStringLiteral("上游缺帧  %1    ·    入口丢帧  %2    ·    订阅丢帧  %3")
            .arg(s.upstreamMissingFrames).arg(s.ingressDroppedFrames).arg(s.subscriberDroppedFrames));
        const bool loss=s.upstreamMissingFrames>0 || m_droppedFrames>0;
        if(m_lossLabel->property("loss").toBool()!=loss){
            m_lossLabel->setProperty("loss",loss);m_lossLabel->style()->unpolish(m_lossLabel);m_lossLabel->style()->polish(m_lossLabel);
        }
    }
    m_frameLabel->setText(source);
}

void RealtimePlotPanel::saveRealtimeConfig() const
{
    if (!m_cfgMgr) {
        return;
    }

    ConfigMap cfg = m_cfgMgr->load();
    ConfigSection &realtime = cfg[QStringLiteral("Realtime")];
    realtime["display_settings_open"]=m_settingsButton->isChecked()?"1":"0";
    realtime.remove(QStringLiteral("command"));
    realtime[QStringLiteral("channels")] = m_rtChEdit ? channelsToText(channelsFromText(m_rtChEdit->text(), 32))
                                                      : m_defaultChannelsText;
    if (realtime.value(QStringLiteral("channels")).isEmpty() && m_rtChEdit) {
        realtime[QStringLiteral("channels")] = m_rtChEdit->text().trimmed();
    }
    realtime[QStringLiteral("wave_points")] = QString::number(m_rtPointsSpin ? m_rtPointsSpin->value() : m_samplesPerView);
    realtime[QStringLiteral("refresh_hz")] = QString::number(m_refreshHzSpin ? m_refreshHzSpin->value() : m_defaultRefreshHz);
    realtime[QStringLiteral("view_mode")] =
        viewModeToConfig(m_viewModeCombo ? m_viewModeCombo->currentData().toInt() : m_defaultViewMode);
    realtime[QStringLiteral("signal_mode")] =
        signalModeToConfig(m_signalModeCombo ? m_signalModeCombo->currentData().toInt() : m_defaultSignalMode);
    realtime[QStringLiteral("reference_mode")] =
        QString::number(m_refModeCombo ? m_refModeCombo->currentData().toInt() : m_defaultRefMode);
    realtime.remove(QStringLiteral("render_mode"));
    realtime.remove(QStringLiteral("refresh_mode"));
    // TDM moved to the global [Session] section; drop the stale page keys.
    realtime.remove(QStringLiteral("tdm_enabled"));
    realtime.remove(QStringLiteral("tdm_phase"));
    realtime[QStringLiteral("stack_y_mode")] = stackYScaleModeToConfig(stackYScaleMode());
    m_cfgMgr->save(cfg);
}

void RealtimePlotPanel::startStream() {
    m_streaming = false;
    m_paused = false;
    if (m_refreshTimer.isActive()) {
        m_refreshTimer.stop();
    }
    if (!stopThreads()) {
        setMonitorStatus(QStringLiteral("错误: 上一次数据流仍在停止中，请稍后重试"), "error");
        return;
    }
    if (m_hub) {
        m_samplingRate = m_hub->sampleRate();
    }
    if (!applyViewLengthInternal(false)) {
        return;
    }
    if (!applyChannelsInternal()) {
        return;
    }
    // NOTE: no saveRealtimeConfig() here — every user-facing edit handler
    // already persists, and startStream runs on page switches and replay
    // seeks where a synchronous config write would just add jank.

    const QString host = m_networkState->host();
    const int controlPort = m_networkState->port();  // typically 7
    const int dataPort = m_networkState->dataPort();

    m_stopFlag = std::make_unique<std::atomic_bool>(false);
    m_rawQueue->clear();
    m_rxBytes = 0;
    m_parsedFrames = 0;
    m_droppedFrames = 0;
    m_leftoverBytes = 0;
    m_lastBufferSamples = 0;
    // V6: the global session is started from the toolbar; the page subscribes
    // to whatever it serves (live or replay).
    qint64 initialFrameIndex = 0;
    if (m_hub) {
        initialFrameIndex = m_hub->addSubscriberWithFrameOrigin(m_rawQueue);
    }
    {
        QMutexLocker locker(&m_streamState->lock);
        m_streamState->droppedFrames = 0;
        m_streamState->timelineEpoch = m_hub ? m_hub->timelineEpoch() : 0;
        m_streamState->metricWindowFrames = 0; // Waveforms only.
        for (int ch : m_streamState->channels) {
            m_streamState->totalSamples[ch] = initialFrameIndex;
        }
    }

    m_sorter = new DataSorter(m_rawQueue,
                              m_streamState,
                              m_stopFlag.get(),
                              m_hub ? m_hub->timelineEpochCounter() : nullptr,
                              m_hub ? m_hub->referenceModeCounter() : nullptr,
                              m_hub ? m_hub->timelineFrameOriginCounter() : nullptr,
                              initialFrameIndex,
                              this);
    DataSorter *const activeSorter = m_sorter;
    m_firstRefreshPending = true;
    connect(m_sorter, &DataSorter::framesParsed, this,
            [this, activeSorter](int frameCount, int leftoverBytes) {
        if (m_sorter != activeSorter) return;
        m_parsedFrames += frameCount;
        m_leftoverBytes = leftoverBytes;
        if (m_firstRefreshPending && m_streaming) {
            m_firstRefreshPending = false;
            QTimer::singleShot(0, this, &RealtimePlotPanel::refresh);
        }
    });
    m_sorter->start();

    m_paused = false;
    m_streaming = true;
    m_refreshTimer.start(refreshIntervalMs());
    const QString mode = controlPort == dataPort ? QStringLiteral("单端口") : QStringLiteral("双端口");
    if(m_hub && m_hub->isReplaying())setMonitorStatus(QStringLiteral("状态: 已订阅文件回放"),"info");
    else setMonitorStatus(
                  QStringLiteral("状态: 实时采集中 %1 (%2 控制:%3 数据:%4)")
                      .arg(host)
                      .arg(mode)
                      .arg(controlPort)
                      .arg(dataPort),
                  "ok");
}

void RealtimePlotPanel::stopStream() {
    m_streaming = false;
    m_paused = false;
    m_firstRefreshPending = false;
    if (m_refreshTimer.isActive()) {
        m_refreshTimer.stop();
    }
    if (stopThreads()) {
        setMonitorStatus(QStringLiteral("状态: 已停止"), "info");
    } else {
        setMonitorStatus(QStringLiteral("状态: 正在停止，请稍候"), "warn");
    }
}

bool RealtimePlotPanel::stopThreads() {
    if (m_hub) {
        m_hub->removeSubscriber(m_rawQueue);
    }
    if (m_stopFlag) {
        m_stopFlag->store(true);
    }
    if (m_rawQueue) {
        m_rawQueue->wakeAll();
    }

    bool allStopped = true;
    if (m_receiver) {
        if (!m_receiver->wait(250)) {
            m_receiver->requestInterruption();
            if (m_rawQueue) {
                m_rawQueue->wakeAll();
            }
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
            if (m_rawQueue) {
                m_rawQueue->wakeAll();
            }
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

void RealtimePlotPanel::pauseStream() {
    m_paused = true;
    setMonitorStatus(QStringLiteral("状态: 已暂停"), "info");
}

void RealtimePlotPanel::resumeStream() {
    m_paused = false;
    setMonitorStatus(QStringLiteral("状态: 实时采集中"), "ok");
}

void RealtimePlotPanel::updateOriginPlots(const QVector<int> &chs,
                                          const QVector<QVector<double>> &samples,
                                          const QVector<qint64> &firstSampleIndices,
                                          bool tdmMode,
                                          bool evenSampleIsFirstLocalEle)
{
    const int mode = displaySignalMode();
    const double effectiveSamplingRate = tdmMode ? m_samplingRate / kTdmPhaseCount : m_samplingRate;
    for (int i = 0; i < chs.size() && i < m_waveWidgets.size(); ++i) {
        if (tdmMode) {
            const QVector<TdmSeries> split =
                splitTdmSeries(firstSampleIndices.value(i), samples.value(i), observationSlots(chs[i],evenSampleIsFirstLocalEle));
            QVector<WaveformWidget::PlotSeries> series;
            series.reserve(split.size());
            double maxAbs = 0.0;
            for (const TdmSeries &part : split) {
                if (part.data.isEmpty()) {
                    continue;
                }
                WaveformWidget::PlotSeries s;
                s.data = transformDisplayData(part.data, mode, effectiveSamplingRate);
                for (double v : s.data) {
                    maxAbs = qMax(maxAbs, std::abs(v));
                }
                const ObservationChannel channel{chs[i],part.localEle};
                s.color = channelSignalColor(channel,m_plotBackground);
                s.label = channelDisplayName(channel);
                if(m_focusIsTdm && channel.relativeId()==m_focusRelative)s.label.prepend(QStringLiteral("› "));
                series.push_back(s);
            }
            m_waveWidgets[i]->setTitle(QStringLiteral("ADC %1 · TDM").arg(chs[i]));
            if (mode == DisplayDc) {
                m_waveWidgets[i]->setYRange(0.0, 1.8);
            } else {
                const double range = qMax(1e-4, maxAbs * 1.15);
                m_waveWidgets[i]->setYRange(-range, range);
            }
            m_waveWidgets[i]->setSeries(series);
        } else {
            m_waveWidgets[i]->setTitle(QStringLiteral("%1ADC %2").arg(!m_focusIsTdm && chs[i]==m_focusRelative?QStringLiteral("› "):QString()).arg(chs[i]));
            const QVector<double> displayData = transformDisplayData(samples.value(i), mode, effectiveSamplingRate);
            if (mode == DisplayDc) {
                m_waveWidgets[i]->setYRange(0.0, 1.8);
            } else {
                double maxAbs = 0.0;
                for (double v : displayData) {
                    maxAbs = qMax(maxAbs, std::abs(v));
                }
                const double range = qMax(1e-4, maxAbs * 1.15);
                m_waveWidgets[i]->setYRange(-range, range);
            }
            WaveformWidget::PlotSeries series;
            series.data=displayData;series.color=channelSignalColor({chs[i],-1},m_plotBackground);
            series.label=channelDisplayName({chs[i],-1});m_waveWidgets[i]->setSeries({series});
        }
    }
}

void RealtimePlotPanel::updateStackPlots(const QVector<int> &chs,
                                         const QVector<QVector<double>> &samples,
                                         const QVector<qint64> &firstSampleIndices,
                                         bool tdmMode,
                                         bool evenSampleIsFirstLocalEle)
{
    QVector<StackWaveformView::Trace> traces;
    traces.reserve(tdmMode ? chs.size() * 2 : chs.size());
    const int mode = displaySignalMode();
    const double effectiveSamplingRate = tdmMode ? m_samplingRate / kTdmPhaseCount : m_samplingRate;

    if (tdmMode) {
        for (int i = 0; i < chs.size(); ++i) {
            const QVector<TdmSeries> split =
                splitTdmSeries(firstSampleIndices.value(i), samples.value(i), observationSlots(chs[i],evenSampleIsFirstLocalEle));
            for (const TdmSeries &part : split) {
                StackWaveformView::Trace trace;
                trace.data = transformDisplayData(part.data, mode, effectiveSamplingRate);
                trace.channel = {chs[i],part.localEle};
                trace.focused = m_focusIsTdm && trace.channel.relativeId()==m_focusRelative;
                traces.push_back(trace);
            }
        }
    } else {
        for (int i = 0; i < chs.size(); ++i) {
            StackWaveformView::Trace trace;
            trace.data = transformDisplayData(samples.value(i), mode, effectiveSamplingRate);
            trace.channel = {chs[i],-1};
            trace.focused = !m_focusIsTdm && chs[i]==m_focusRelative;
            traces.push_back(trace);
        }
    }

    const int count=traces.size();
    const int rows=count>16?(count+1)/2:count;
    m_stackLeftView->setTraces(traces.mid(0,rows),rows);
    m_stackRightView->setTraces(traces.mid(rows),rows);
    m_stackRightView->setVisible(count>rows);
}


void RealtimePlotPanel::refresh() {
    if (!m_streaming) {
        return;
    }
    updateFooter();
    if (m_paused) return;

    const bool tdmMode = m_tdmCheckbox && m_tdmCheckbox->isChecked();
    const bool evenSampleIsFirstLocalEle = !m_tdmPhaseCombo || m_tdmPhaseCombo->currentData().toInt() == 0;
    const int rawSamplesPerView = tdmMode ? m_samplesPerView * kTdmPhaseCount : m_samplesPerView;
    QVector<int> chs;
    QVector<QVector<double>> samples;
    QVector<qint64> firstSampleIndices;
    int maxBuffered = 0;
    {
        QMutexLocker locker(&m_streamState->lock);
        chs = m_streamState->channels;
        samples.reserve(chs.size());
        firstSampleIndices.reserve(chs.size());
        for (int ch : chs) {
            auto it = m_streamState->buffers.constFind(ch);
            if (it == m_streamState->buffers.cend()) {
                samples.push_back({});
                firstSampleIndices.push_back(0);
                continue;
            }
            const QQueue<double> &q = it.value();
            maxBuffered = qMax(maxBuffered, q.size());
            const int count = qMin(rawSamplesPerView, q.size());
            QVector<double> data;
            data.reserve(count);
            const int start = q.size() - count;
            for (int j = start; j < q.size(); ++j) {
                data.push_back(q.at(j));
            }
            samples.push_back(data);
            const qint64 totalSamples = m_streamState->totalSamples.value(ch, q.size());
            firstSampleIndices.push_back(qMax<qint64>(0, totalSamples - count));
        }
    }

    if(chs.isEmpty())return; // Keep the selection warning visible.
    if (stackMode()) {
        updateStackPlots(chs, samples, firstSampleIndices, tdmMode, evenSampleIsFirstLocalEle);
    } else {
        updateOriginPlots(chs, samples, firstSampleIndices, tdmMode, evenSampleIsFirstLocalEle);
    }
    m_lastBufferSamples = maxBuffered;
    const QString detail=QStringLiteral("预览已解析 %1 帧 · ADC 缓存 %2 帧 · 残余 %3 B")
        .arg(m_parsedFrames).arg(m_lastBufferSamples).arg(m_leftoverBytes);
    setMonitorStatus(detail+(m_hub && !m_hub->isReplaying()?QStringLiteral(" · 已接收 %1 B").arg(m_rxBytes):QString()),
                     m_droppedFrames>0?"warn":"info");
}

void RealtimePlotPanel::onActivated() {
    if (m_hub && m_hub->isRunning() && !m_streaming) {
        startStream();
    }
}

void RealtimePlotPanel::onDeactivated() {
    if (m_streaming) {
        stopStream();
    }
}

void RealtimePlotPanel::shutdown() {
    if (m_saveDebounceTimer.isActive()) {
        m_saveDebounceTimer.stop();
        saveRealtimeConfig();
    }
    stopStream();
    // closeEvent() destroys the page right after this returns; a receiver or
    // sorter that outlived stopThreads()' bounded waits would then be a
    // running QThread destroyed with its stop flag freed underneath it. Join
    // unconditionally here (sweep/analyzer pages do the same).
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

void RealtimePlotPanel::setSessionHub(SessionHub *hub) {
    m_hub = hub;
    if (!m_hub) return;
    connect(m_hub,&SessionHub::stateChanged,this,[this](){updateFooter();});
    updateFooter();
    // Seed the global software reference from this page's persisted choice.
    if (m_refModeCombo) m_hub->setReferenceMode(m_refModeCombo->currentData().toInt());
    if (TdmContext *tdm = m_hub->tdmContext()) {
        applyTdmState(tdm->enabled(), tdm->pair02());
        connect(tdm, &TdmContext::changed, this, &RealtimePlotPanel::applyTdmState);
    }
    connect(m_hub, &SessionHub::connectionStateChanged, this, [this](bool connected) {
        if (!connected && m_streaming) {
            setMonitorStatus(QStringLiteral("状态: 采集连接已断开"), "warn");
        }
    });
    connect(m_hub, &SessionHub::connectionEvent, this, [this](const QString &msg) {
        if (m_streaming) setMonitorStatus(QStringLiteral("状态: %1").arg(msg), "ok");
    });
    connect(m_hub,
            &SessionHub::timelineReset,
            this,
            [this](quint64 epoch, qint64 targetFrame) {
        resetTimelineState(epoch, targetFrame);
    });
}

void RealtimePlotPanel::applyTdmState(bool enabled, bool evenFirst) {
    const bool changed=m_appliedTdm!=enabled || m_appliedPair02!=evenFirst;
    m_appliedTdm=enabled;m_appliedPair02=evenFirst;
    if (m_tdmCheckbox) {
        const QSignalBlocker blocker(m_tdmCheckbox);
        m_tdmCheckbox->setChecked(enabled);
    }
    if (m_tdmPhaseCombo) {
        const QSignalBlocker blocker(m_tdmPhaseCombo);
        setComboCurrentData(m_tdmPhaseCombo, evenFirst ? 0 : 1);
        m_tdmPhaseCombo->setEnabled(enabled);
    }
    // The checkbox may already reflect a user click; compare the last applied mode.
    if (changed) {
        applyViewLengthInternal(false);
        applyChannelsInternal(true); // The raw ADC buffers are independent of the display pair.
    }
    refresh();
}

void RealtimePlotPanel::resetTimelineState(quint64 epoch, qint64 targetFrame)
{
    // Seek barrier: the DataSorter keeps running and drops stale chunks by
    // itself (epoch check), so a seek only needs the buffers/plots cleared —
    // no thread teardown, no GUI-blocking waits.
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
    for (WaveformWidget *widget : m_waveWidgets) {
        if (widget) widget->setSeries({});
    }
    if (m_stackLeftView) m_stackLeftView->setTraces({});
    if (m_stackRightView) {m_stackRightView->setTraces({});m_stackRightView->hide();}
    m_parsedFrames = 0;
    m_leftoverBytes = 0;
    m_lastBufferSamples = 0;
    m_firstRefreshPending = m_streaming;
}

void RealtimePlotPanel::setWaveTheme(const QMap<QString, QString> &palette) {
    m_plotBackground=QColor(palette.value("plotBg",m_plotBackground.name()));
    for (WaveformWidget *w : m_waveWidgets) {
        w->setPaletteColors(palette);
    }
    if (m_stackLeftView) {
        m_stackLeftView->setThemePalette(palette);
    }
    if (m_stackRightView) {
        m_stackRightView->setThemePalette(palette);
    }
}

void RealtimePlotPanel::onNetworkChanged(const QString &, int) {
    if (m_streaming) {
        stopStream();
        setMonitorStatus(QStringLiteral("状态: 网络端点已更改，请重新开始采集"), "warn");
    }
}

void RealtimePlotPanel::onGetChannelAddress() {
    QVector<int> channels = m_channelState->selectedGlobalChannels();
    if (channels.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("读取通道地址"), QStringLiteral("请先在1024通道分布页面选择通道"));
        return;
    }
    const int limit=m_tdmCheckbox->isChecked()?16:32;
    if(channels.size()>limit){
        setMonitorStatus(QStringLiteral("通道图选了 %1 个 ADC；本页最多 %2 个，保留原选择").arg(channels.size()).arg(limit),"warn");
        return;
    }

    QStringList txt;
    for (int ch : channels) {
        txt << QString::number(ch);
    }
    selectLocalChannels();
    m_rtChEdit->setText(txt.join(','));
    if (applyChannelsInternal()) {
        scheduleSaveRealtimeConfig();
        if (m_streaming) startStream();
    }
}

}  // namespace ccv2
