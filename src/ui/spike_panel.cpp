#include "ui/spike_panel.h"
#include <QLocale>
#include "ui/compact_spin_box.h"
#include "core/observation_group.h"
#include "ui/observation_controls.h"
#include "ui/channel_presentation.h"
#include "ui/spike_page_layout.h"

#include <cmath>
#include <algorithm>
#include <array>
#include <functional>

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLineEdit>
#include <QMenu>
#include <QRegularExpression>
#include <QStandardItemModel>
#include <QTableWidget>
#include <QTabBar>
#include <QDoubleSpinBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSizePolicy>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QToolButton>
#include "ui/widgets/observation_window.h"
#include <QStringList>
#include <QVBoxLayout>

#include "config/config_manager.h"
#include "core/channel_routing.h"
#include "core/constants.h"
#include "core/tdm_context.h"
#include "service/session_hub.h"
#include "ui/widgets/spike_detail_window.h"
#include "ui/widgets/spike_grid_view.h"

namespace ccv2 {

// The all-channel menu remains reachable at any width. Only complete shortcuts
// are shown in the space left before it, without adding another row to the grid.
class TriggerShortcuts final : public QWidget {
public:
    TriggerShortcuts(){
        setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);setFixedHeight(32);
        for(auto &b:buttons){
            b=new QToolButton(this);b->setObjectName("spikeTriggerLink");
            b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);b->setIconSize({5,12});
            b->setCursor(Qt::PointingHandCursor);b->hide();
            connect(b,&QToolButton::pressed,this,[this,b]{
                pressed=b->property("lane").toInt();pressedRevision=revision;
            });
            connect(b,&QToolButton::clicked,this,[this,b]{
                if(pressed==b->property("lane").toInt() && pressedRevision==revision && open)open(pressed,revision);
            });
        }
    }
    std::function<void(int,quint64)> open;
    void setChannels(const QVector<int> &ids,const QVector<qint64> &counts,bool tdm,int offset,quint64 generation){
        revision=generation;used=qMin(int(buttons.size()),int(ids.size()));
        for(int i=0;i<used;++i){
            const int lane=ids[i];auto *b=buttons[i];
            const auto id=sourceChannelForLane(lane,tdm,offset);
            const auto name=channelDisplayName(id);
            const auto color=channelSignalColor(id,background);
            if(b->property("ink").value<QColor>()!=color){
                QPixmap pix(5,12);pix.fill(color);b->setIcon(QIcon(pix));b->setProperty("ink",color);
            }
            b->setProperty("lane",lane);
            b->setText(QStringLiteral("%1   %2 次").arg(name).arg(counts[lane]));
            b->setToolTip(QStringLiteral("打开 %1 的留存波形").arg(name));
        }
        arrange();
    }
    QColor background{QStringLiteral("#151a20")};
protected:
    void resizeEvent(QResizeEvent *e) override {QWidget::resizeEvent(e);arrange();}
private:
    void arrange(){
        int x=0;
        for(int i=0;i<int(buttons.size());++i){
            auto *b=buttons[i];int w=b->sizeHint().width();
            bool fits=i<used && x+w<=width();
            b->setVisible(fits);
            if(fits)b->setGeometry(x,1,w,height()-2);
            x+=w+4;
        }
    }
    std::array<QToolButton*,4> buttons{};
    int used=0,pressed=-1;
    quint64 revision=0,pressedRevision=0;
};

namespace {

constexpr int kQueueChunks = 256;
enum GridScope { AllChannels, LocalChannels, SharedChannels };

QTabBar *slotPages(const QString &name) {
    auto *pages=new QTabBar;
    pages->setObjectName(name);pages->setAccessibleName(QStringLiteral("TDM ADC 分页"));
    pages->setExpanding(true);pages->setDrawBase(false);
    for(int page=0;page<spikepage::pages;++page)
        pages->addTab(QStringLiteral("ADC %1–%2").arg(spikepage::firstAdc(page)).arg(spikepage::firstAdc(page+1)-1));
    return pages;
}

QString rangeText(const QVector<int> &ids) {
    QStringList parts;
    for(qsizetype i=0;i<ids.size();++i){
        const int first=ids[i];
        while(i+1<ids.size() && ids[i+1]==ids[i]+1)++i;
        parts << (first==ids[i]?QString::number(first):QStringLiteral("%1-%2").arg(first).arg(ids[i]));
    }
    return parts.join(',');
}

bool parseRanges(const QString &text,int count,QVector<int> &result) {
    static const QRegularExpression separators(QStringLiteral("[,，;；、\\s]+"));
    static const QRegularExpression range(QStringLiteral("^([0-9]+)(?:-([0-9]+))?$"));
    QVector<bool> checked(count,false);
    static const QRegularExpression dash(QStringLiteral("\\s*[-–～~]\\s*"));
    QString normalized=text;
    for(const auto &token:normalized.replace(dash,QStringLiteral("-")).split(separators,Qt::SkipEmptyParts)){
        const auto match=range.match(token);
        if(!match.hasMatch())return false;
        bool ok=false; const int first=match.captured(1).toInt(&ok);
        if(!ok)return false;
        const int last=match.captured(2).isEmpty()?first:match.captured(2).toInt(&ok);
        if(!ok || first>last || last>=count)return false;
        for(int i=first;i<=last;++i)checked[i]=true;
    }
    result.clear();
    for(int i=0;i<count;++i)if(checked[i])result<<i;
    return true;
}

void setStatusLine(QLabel *label, const QString &text, const char *state) {
    if (!label) return;
    label->setText(text);
    label->setProperty("state", state);
    label->style()->unpolish(label);
    label->style()->polish(label);
}

QMap<int, double> parseThresholdOverrides(const QString &text) {
    QMap<int, double> result;
    const QStringList entries = text.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (const QString &entry : entries) {
        const QStringList parts = entry.split(QLatin1Char(':'));
        if (parts.size() != 2) continue;
        bool laneOk = false;
        bool valueOk = false;
        const int lane = parts[0].toInt(&laneOk);
        const double value = parts[1].toDouble(&valueOk);
        if (laneOk && valueOk && lane >= 0 && value > 0.0 &&
            std::isfinite(value)) {
            result.insert(lane, value);
        }
    }
    return result;
}

QString serializeThresholdOverrides(const QMap<int, double> &overrides) {
    QStringList entries;
    entries.reserve(overrides.size());
    for (auto it = overrides.cbegin(); it != overrides.cend(); ++it) {
        entries.push_back(
            QStringLiteral("%1:%2").arg(it.key()).arg(it.value(), 0, 'f', 3));
    }
    return entries.join(QLatin1Char(';'));
}

}  // namespace

SpikePanel::SpikePanel(ConfigManager *cfgMgr, QWidget *parent)
    : QWidget(parent),
      m_cfgMgr(cfgMgr),
      m_rawQueue(std::make_shared<ThreadSafeQueue<QByteArray>>(kQueueChunks)) {
    buildUi();
    loadConfig();

    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(500);
    connect(&m_saveTimer, &QTimer::timeout, this, [this]() { saveConfig(); });

    connect(&m_refreshTimer, &QTimer::timeout, this, &SpikePanel::refresh);
    m_refreshTimer.setInterval(50);  // 20 Hz snippet pull
}

SpikePanel::~SpikePanel() {
    shutdown();
}

int SpikePanel::laneCount() const {
    return kChannelsTotal * (m_tdmEnabled ? 4 : 1);
}

double SpikePanel::procSampleRate() const {
    const double fs = m_hub ? m_hub->sampleRate() : 20000.0;
    return m_tdmEnabled ? fs / kTdmPhaseCount : fs;
}

void SpikePanel::buildUi() {
    auto *root = new QHBoxLayout(this);
    root->setContentsMargins(6,6,6,6);
    root->setSpacing(10);
    auto *left=addPlotSidebar(root,"spikeRetentionControls");
    auto *observation=addPlotSection(left,QStringLiteral("观察"));
    auto *mode=addPlotSection(left,QStringLiteral("采样模式"));
    auto *detector=addPlotSection(left,QStringLiteral("检测与留存"));
    auto *view=addPlotSection(left,QStringLiteral("显示"));
    auto *tdmRow = new QHBoxLayout;tdmRow->setSpacing(6);
    m_tdmCheck = new QCheckBox(QStringLiteral("TDM 留存"));
    m_tdmCheck->setObjectName(QStringLiteral("spikeRetentionTdm"));
    m_tdmCheck->setToolTip(QStringLiteral("与通道总览共用模式切换；实时源用 SPI 回读确认，回放只改变文件解读。TDM 每路使用 ADC 帧率 / 4。"));
    m_tdmPhaseCombo = new QComboBox;
    m_tdmPhaseCombo->setObjectName(QStringLiteral("spikeRetentionTdmPair"));
    m_tdmPhaseCombo->addItem(QStringLiteral("相位 0 / 2"), 0);
    m_tdmPhaseCombo->addItem(QStringLiteral("相位 1 / 3"), 1);
    m_tdmRateLabel = new QLabel;
    m_tdmRateLabel->setWordWrap(true);
    tdmRow->addWidget(m_tdmCheck);tdmRow->addWidget(m_tdmPhaseCombo,1);
    mode->addRow(tdmRow);
    m_tdmRateLabel->setProperty("role","caption");mode->addRow(m_tdmRateLabel);
    connect(m_tdmCheck, &QCheckBox::toggled, this, [this](bool enabled) {
        if (m_hub && m_hub->tdmContext()) {
            auto *context=m_hub->tdmContext();
            { const QSignalBlocker guard(m_tdmCheck); m_tdmCheck->setChecked(context->enabled()); }
            context->requestMode(enabled);
        }
        else applyTdmState(enabled, m_tdmPair02);
    });
    connect(m_tdmPhaseCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        const bool pair02 = m_tdmPhaseCombo->currentData().toInt() == 0;
        if (m_hub && m_hub->tdmContext()) m_hub->tdmContext()->setPair02(pair02);
        else applyTdmState(m_tdmEnabled, pair02);
    });
    updateTdmControls();

    // --- control bar -------------------------------------------------------
    auto *observationRow=new QHBoxLayout;observationRow->setSpacing(6);
    auto *watch=plotButton(PlotTool::Observe,QStringLiteral("打开观察窗"));
    watch->setProperty("variant","primary");
    auto *pin=new QPushButton(QStringLiteral("加入共享组"));pin->setProperty("variant","secondary");
    m_pinSelected=pin;
    m_observationSource=new QComboBox;
    m_observationSource->setObjectName("spikeGridScope");
    m_observationSource->addItem(QStringLiteral("全部通道"),AllChannels);
    m_observationSource->addItem(QStringLiteral("本页自选"),LocalChannels);
    m_observationSource->addItem(QStringLiteral("共享观察组"),SharedChannels);
    static_cast<QStandardItemModel*>(m_observationSource->model())->item(SharedChannels)->setEnabled(false);
    observation->addRow(QStringLiteral("主图显示"),m_observationSource);
    auto *pick=new QPushButton(QStringLiteral("选择通道…"));
    pick->setObjectName("spikePickChannels");
    observation->addRow(pick);
    connect(pick,&QPushButton::clicked,this,&SpikePanel::pickDisplayChannels);
    connect(m_observationSource,&QComboBox::activated,this,[this](int index){
        if(index==LocalChannels && (m_tdmEnabled?m_customTdm:m_customAdcs).isEmpty() &&
           !pickDisplayChannels()) m_observationSource->setCurrentIndex(m_lastNonLocalScope);
    });
    connect(m_observationSource,&QComboBox::currentIndexChanged,this,[this]{
        if(m_observationSource->currentIndex()!=LocalChannels)m_lastNonLocalScope=m_observationSource->currentIndex();
        m_watchShared=m_observationSource->currentData().toInt()!=LocalChannels;
        applyObservationGroup();
    });
    observationRow->addWidget(watch,1);observationRow->addWidget(pin,1);observation->addRow(observationRow);
    m_phaseOffset=new QComboBox;
    for(int p=0;p<4;++p)m_phaseOffset->addItem(QString::number(p),p);
    m_phaseConfirmed=new QCheckBox(QStringLiteral("已核对本次映射"));
    m_phaseStatus=new QLabel(QStringLiteral("TDM物理电极身份需源端依据或已知输入核对"));
    m_phaseStatus->setProperty("role","caption");m_phaseStatus->setWordWrap(true);
    m_phaseOffset->setToolTip(QStringLiteral("物理相位=(源帧索引+偏移)%4；不是自动校准。仅用于本页检测与观察组。"));
    m_phaseConfirmed->setToolTip(QStringLiteral("只表示用户已核对本次映射，不证明芯片不会在连续时间戳下换相；重连/跳转/异常后必须重核。"));
    connect(watch,&QPushButton::clicked,this,[this]{
        const int scope=m_observationSource->currentData().toInt();
        m_watchShared=scope==SharedChannels || (scope==AllChannels && m_sharedObservation && !m_sharedObservation->channels().isEmpty());
        if(scope==AllChannels && !m_watchShared && displayedObservationGroup().isEmpty() && m_selectedLane>=0)
            setObservationGroup({m_selectedLane});
        showObservationGroup();
    });
    connect(pin,&QPushButton::clicked,this,[this](){
        if(m_selectedLane<0 || m_selectedLane>=laneCount())return;
        if(m_sharedObservation){
            const int id=m_tdmEnabled?observationToRelativeId(m_selectedLane):m_selectedLane;
            m_sharedObservation->add({{m_tdmEnabled?id/4:id,m_tdmEnabled?id%4:-1}});
        }else observeChannel(thresholdKeyForLane(m_selectedLane),m_tdmEnabled);
    });
    connect(m_phaseOffset,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](){
        invalidatePhase(QStringLiteral("相位偏移已修改，请重新核对"));
        applyObservationGroup();scheduleSaveConfig();
        if(m_grid)m_grid->rebuildAll();
    });
    connect(m_phaseConfirmed,&QCheckBox::toggled,this,[this](bool checked){
        if(checked){m_phaseStatus->setText(QStringLiteral("显示源相对槽 R0–R3，非物理电极标定"));if(m_tdmEnabled&&!m_running&&(isVisible()||(m_observation&&m_observation->isVisible())))startDetection();}
        else if(m_tdmEnabled)invalidatePhase(QStringLiteral("相位未确认，暂停TDM检测"));
    });
    m_phaseOffset->setEnabled(m_tdmEnabled);m_phaseConfirmed->setEnabled(m_tdmEnabled);
    m_phaseStatus->setVisible(m_tdmEnabled);

    m_gainCombo = new QComboBox;
    m_gainCombo->addItem(QStringLiteral("60×"), 60.0);
    m_gainCombo->addItem(QStringLiteral("180×"), 180.0);
    m_gainCombo->setToolTip(
        QStringLiteral("输入等效电压 = ADC 侧电压 ÷ 此增益。"
                       "请与采集时的 REC 增益一致；这里不修改硬件。"));
    detector->addRow(QStringLiteral("折合增益"),m_gainCombo);
    auto *threshold=new QHBoxLayout;threshold->setSpacing(6);
    m_threshModeCombo = new QComboBox;
    m_threshModeCombo->addItem(QStringLiteral("RMS 倍数"), 0);
    m_threshModeCombo->addItem(QStringLiteral("绝对值 µV"), 1);
    threshold->addWidget(m_threshModeCombo,1);
    m_threshSpin = new QDoubleSpinBox;
    m_threshSpin->setRange(0.5, 500.0);
    m_threshSpin->setDecimals(2);
    m_threshSpin->setValue(4.0);
    m_threshSpin->setSuffix(QStringLiteral(" ×RMS"));
    m_threshSpin->setToolTip(QStringLiteral("RMS 倍数模式: 阈值 = 倍数 × 该通道噪声 RMS"));
    threshold->addWidget(m_threshSpin,1);detector->addRow(QStringLiteral("阈值"),threshold);

    m_polarityCombo = new QComboBox;
    m_polarityCombo->addItem(QStringLiteral("负向"), 1);
    m_polarityCombo->addItem(QStringLiteral("正向"), 0);
    detector->addRow(QStringLiteral("极性"),m_polarityCombo);
    m_hpSpin = new CompactDoubleSpinBox;m_hpSpin->setDecimals(3);
    m_hpSpin->setRange(50, 1000);
    m_hpSpin->setValue(250);
    m_hpSpin->setSuffix(QStringLiteral(" Hz"));
    detector->addRow(QStringLiteral("高通"),m_hpSpin);
    m_lowpassValue=new QLabel;m_lowpassValue->setObjectName("retentionActualLowpass");
    detector->addRow(QStringLiteral("实际低通"),m_lowpassValue);
    m_filterDesign=new QComboBox;
    m_filterDesign->setObjectName("retentionFilterDesign");
    m_filterDesign->addItems({QStringLiteral("原有高通＋低通"),QStringLiteral("Open Ephys 1.0.2")});
    m_filterDesign->setToolTip(QStringLiteral("仅带通内核与 Open Ephys 1.0.2 相同，不改变阈值越过点对齐。"));
    detector->addRow(QStringLiteral("带通实现"),m_filterDesign);

    m_notchCombo = new QComboBox;
    m_notchCombo->addItem(QStringLiteral("陷波 关"), 0);
    m_notchCombo->addItem(QStringLiteral("陷波 50Hz"), 50);
    m_notchCombo->addItem(QStringLiteral("陷波 60Hz"), 60);
    detector->addRow(QStringLiteral("陷波"),m_notchCombo);
    auto *window=new QHBoxLayout;window->setSpacing(6);
    m_preSpin = new QDoubleSpinBox;
    m_preSpin->setRange(0.1, 2.0);
    m_preSpin->setDecimals(2);
    m_preSpin->setSingleStep(0.1);
    m_preSpin->setValue(0.4);
    m_preSpin->setSuffix(QStringLiteral(" ms前"));
    window->addWidget(m_preSpin,1);
    m_postSpin = new QDoubleSpinBox;
    m_postSpin->setRange(0.2, 4.0);
    m_postSpin->setDecimals(2);
    m_postSpin->setSingleStep(0.1);
    m_postSpin->setValue(1.2);
    m_postSpin->setSuffix(QStringLiteral(" ms后"));
    window->addWidget(m_postSpin,1);detector->addRow(QStringLiteral("窗口"),window);
    m_retainSpin = new QSpinBox;
    m_retainSpin->setRange(20, 2000);
    m_retainSpin->setSingleStep(50);
    m_retainSpin->setValue(200);
    m_retainSpin->setSuffix(QStringLiteral(" 条/通道"));
    m_retainSpin->setToolTip(QStringLiteral("每个通道叠加保留的波形条数"));
    detector->addRow(QStringLiteral("容量"),m_retainSpin);
    m_yScaleSpin = new QDoubleSpinBox;
    m_yScaleSpin->setRange(10.0, 5000.0);
    m_yScaleSpin->setDecimals(0);
    m_yScaleSpin->setSingleStep(25.0);
    m_yScaleSpin->setValue(200.0);
    m_yScaleSpin->setSuffix(QStringLiteral(" µV"));
    m_yScaleSpin->setToolTip(QStringLiteral("上下刻度的总跨度；200 µV 表示 ±100 µV。"));
    view->addRow(QStringLiteral("纵轴跨度"),m_yScaleSpin);
    m_autoScaleCheck = new QCheckBox(QStringLiteral("自动量程"));
    m_autoScaleCheck->setToolTip(QStringLiteral("每格独立调整跨度；关闭后可按相同比例比较各通道。"));
    view->addRow(m_autoScaleCheck);
    m_fadeCheck = new QCheckBox(QStringLiteral("旧波形淡出"));
    m_fadeCheck->setChecked(true);
    view->addRow(m_fadeCheck);
    m_columnsSpin = new QSpinBox;
    m_columnsSpin->setRange(0, 64);
    m_columnsSpin->setValue(0);
    m_columnsSpin->setSpecialValueText(QStringLiteral("自动"));
    view->addRow(QStringLiteral("列数"),m_columnsSpin);
    auto *actions=new QHBoxLayout;actions->setSpacing(6);
    m_btnPause=plotButton(PlotTool::Pause);
    compactPlotButton(m_btnPause);m_btnPause->setCheckable(true);
    m_btnPause->setAccessibleName(QStringLiteral("暂停显示"));
    m_btnPause->setToolTip(m_btnPause->accessibleName());
    m_btnClear=new QPushButton(QStringLiteral("清空留存"));
    m_btnClear->setProperty("variant","danger");
    actions->addWidget(m_btnClear,1);actions->addWidget(m_btnPause);
    observation->addRow(actions);
    left->addStretch(1);

    m_status=new QLabel(QStringLiteral("未开始"));
    m_status->setObjectName("spikeRunStatus");
    m_status->setProperty("role","page-footer");m_status->setProperty("state","info");
    m_status->setWordWrap(true);

    // --- full-array grid ---------------------------------------------------
    auto *gridWrap = new QWidget;
    gridWrap->setProperty("role", "plot-area");
    auto *gridLayout = new QVBoxLayout(gridWrap);
    gridLayout->setContentsMargins(6, 6, 6, 6);
    gridLayout->setSpacing(4);
    m_gridTitle = new QLabel;
    m_gridTitle->setToolTip(QStringLiteral("滤后输入等效 Spike 波形（µV）"));
    m_gridTitle->setObjectName(QStringLiteral("monitorTitle"));
    auto *heading=new QHBoxLayout;
    heading->addWidget(m_gridTitle);heading->addStretch();
    m_gridCaption=new QLabel;
    m_gridCaption->setProperty("role","caption");
    heading->addWidget(m_gridCaption);gridLayout->addLayout(heading);
    m_phaseBar=new QWidget;
    auto *mapping=new QHBoxLayout(m_phaseBar);mapping->setContentsMargins(0,0,0,0);
    mapping->addWidget(new QLabel(QStringLiteral("TDM 相位偏移")));
    mapping->addWidget(m_phaseOffset);mapping->addWidget(m_phaseConfirmed);
    mapping->addWidget(m_phaseStatus,1);gridLayout->addWidget(m_phaseBar);
    m_phaseBar->setVisible(m_tdmEnabled);
    m_triggered=new QToolButton;
    m_triggered->setObjectName("spikeTriggeredChannels");
    m_triggered->setPopupMode(QToolButton::InstantPopup);
    m_triggered->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_triggered->setToolTip(QStringLiteral("全部分页累计留存的触发通道；选择通道查看波形"));
    auto *menu=new QMenu(m_triggered);m_triggered->setMenu(menu);
    connect(menu,&QMenu::aboutToShow,this,&SpikePanel::populateTriggerMenu);
    auto *resultRow=new QHBoxLayout;resultRow->setSpacing(6);
    m_triggerLabel=new QLabel;m_triggerLabel->setProperty("role","field-label");
    resultRow->addWidget(m_triggerLabel);
    m_triggerShortcuts=new TriggerShortcuts;
    m_triggerShortcuts->open=[this](int lane,quint64 generation){openTriggeredLane(lane,generation);};
    resultRow->addWidget(m_triggerShortcuts,1);resultRow->addWidget(m_triggered);
    gridLayout->addLayout(resultRow);
    m_slotPages=slotPages("spikeSlotPages");
    gridLayout->addWidget(m_slotPages);
    updateTriggerSummary({});
    connect(m_slotPages,&QTabBar::currentChanged,this,[this]{updateLaneLabels();});
    m_grid = new SpikeGridView;
    m_grid->setMinimumHeight(200);
    m_grid->setLaneNameProvider([this](int lane){return laneName(lane);});
    // The array grid is an activity overview. One fresh waveform per lane and
    // refresh is enough; the pop-out detail view keeps the denser history.
    m_grid->setSnippetDrawLimits(1, 8);
    gridLayout->addWidget(m_grid,1);
    gridLayout->addWidget(m_status);
    root->addWidget(gridWrap, 1);

    m_store.configure(kChannelsTotal, 33, 200);
    m_grid->setStore(&m_store);
    m_detailWindow = new SpikeDetailWindow(this);
    m_observation=new ObservationWindow(this);
    connect(m_observation,&ObservationWindow::groupEdited,this,&SpikePanel::setObservationGroup);
    connect(m_observation,&ObservationWindow::channelSelected,this,[this](int id){
        focusRelativeChannel(m_tdmEnabled?observationToRelativeId(id):id,m_tdmEnabled);
        emit channelFocused(id,m_tdmEnabled);
    });
    connect(m_observation,&QDialog::finished,this,[this](){if(m_worker)m_worker->setObservationGroup({});if(!isVisible())onDeactivated();});
    connect(m_detailWindow, &QDialog::finished, this, [this]() {
        m_detailWindow->setPinned(false);
        if (m_worker) m_worker->setObservedLane(-1);
        if (!isVisible()) onDeactivated();
    });
    connect(m_detailWindow, &SpikeDetailWindow::pinChanged, this, [this](bool pinned) {
        if (!pinned && !isVisible()) onDeactivated();
    });
    m_detailWindow->setStore(&m_store);
    updateLaneLabels();

    connect(m_grid, &SpikeGridView::laneClicked, this, [this](int lane){m_selectedLane=lane;m_grid->setSelectedLane(lane);updateGridCaption();emit channelFocused(thresholdKeyForLane(lane),m_tdmEnabled);});
    connect(m_grid, &SpikeGridView::laneDoubleClicked,this,&SpikePanel::showLaneDetail);
    connect(m_detailWindow, &SpikeDetailWindow::thresholdOverrideChanged,
            this, &SpikePanel::setLaneThresholdOverride);
    connect(m_detailWindow, &SpikeDetailWindow::displayOptionsChanged, this,
            [this](double yFullScaleUv, bool autoScale, bool fade,
                   int overlayCount) {
        m_detailYScaleUv = yFullScaleUv;
        m_detailAutoScale = autoScale;
        m_detailFade = fade;
        m_detailOverlayCount = overlayCount;
        scheduleSaveConfig();
    });

    // Detector/window changes must rebuild the worker; view-only options do not.
    auto restart = [this]() { scheduleSaveConfig(); restartDetection(); };
    connect(m_gainCombo, &QComboBox::currentIndexChanged, this,
            [restart](int) { restart(); });
    connect(m_threshModeCombo, &QComboBox::currentIndexChanged, this, [this, restart](int) {
        const bool absolute = m_threshModeCombo->currentData().toInt() == 1;
        m_threshSpin->setSuffix(absolute ? QStringLiteral(" µV") : QStringLiteral(" ×RMS"));
        m_threshSpin->setValue(absolute ? 50.0 : 4.0);
        restart();
    });
    connect(m_threshSpin, &QDoubleSpinBox::valueChanged, this, [restart](double) { restart(); });
    connect(m_polarityCombo, &QComboBox::currentIndexChanged, this, [restart](int) { restart(); });
    connect(m_filterDesign,&QComboBox::currentIndexChanged,this,[restart](int){restart();});
    connect(m_hpSpin, &QDoubleSpinBox::valueChanged, this, [restart](double) { restart(); });
    connect(m_notchCombo, &QComboBox::currentIndexChanged, this, [restart](int) { restart(); });
    connect(m_preSpin, &QDoubleSpinBox::valueChanged, this, [restart](double) { restart(); });
    connect(m_postSpin, &QDoubleSpinBox::valueChanged, this, [restart](double) { restart(); });
    connect(m_retainSpin, &QSpinBox::valueChanged, this, [restart](int) { restart(); });

    connect(m_yScaleSpin, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        m_grid->setYFullScaleMicrovolts(v);
        updateObservationSource();
        scheduleSaveConfig();
    });
    connect(m_autoScaleCheck, &QCheckBox::toggled, this, [this](bool on) {
        m_grid->setAutoScale(on);
        scheduleSaveConfig();
    });
    connect(m_fadeCheck, &QCheckBox::toggled, this, [this](bool on) {
        m_grid->setFadeEnabled(on);
        scheduleSaveConfig();
    });
    connect(m_columnsSpin, &QSpinBox::valueChanged, this, [this](int v) {
        m_grid->setColumns(v);
        scheduleSaveConfig();
    });
    connect(m_btnPause, &QPushButton::toggled, this, [this](bool on) {
        m_paused = on;
        setPlotTool(m_btnPause,on?PlotTool::Resume:PlotTool::Pause);
        m_btnPause->setAccessibleName(on?QStringLiteral("继续显示"):QStringLiteral("暂停显示"));
        m_btnPause->setToolTip(m_btnPause->accessibleName());
    });
    connect(m_btnClear, &QPushButton::clicked, this, &SpikePanel::clearAll);
}

SpikeDetectConfig SpikePanel::currentConfig() const {
    SpikeDetectConfig cfg;
    const double fs = procSampleRate();
    cfg.inputGain =
        m_gainCombo ? m_gainCombo->currentData().toDouble() : 60.0;
    cfg.proc.sampleRate = fs;
    cfg.proc.band = SpikeProcConfig::SpikeBand;
    cfg.proc.filterOrder = 2;
    cfg.proc.openEphysBandpass=m_filterDesign->currentIndex()==1;
    cfg.proc.notchHz = m_notchCombo ? m_notchCombo->currentData().toInt() : 0;
    cfg.proc.highpassHz = m_hpSpin ? m_hpSpin->value() : 250.0;
    cfg.proc.spikeLowpassHz = std::min(6000.0,std::floor(fs*0.45*1000)/1000);
    cfg.proc.negativePolarity =
        m_polarityCombo ? m_polarityCombo->currentData().toInt() == 1 : true;
    cfg.proc.absoluteThreshold =
        m_threshModeCombo ? m_threshModeCombo->currentData().toInt() == 1 : false;
    if (cfg.proc.absoluteThreshold) {
        const double magnitude = (m_threshSpin ? m_threshSpin->value() : 50.0) * 1e-6;
        cfg.proc.absThresholdV = cfg.proc.negativePolarity ? -magnitude : magnitude;
    } else {
        cfg.proc.rmsMultiple = m_threshSpin ? m_threshSpin->value() : 4.0;
    }
    cfg.proc.refractoryMs = 1.0;
    cfg.preSamples = qMax(1, static_cast<int>(std::lround((m_preSpin ? m_preSpin->value() : 0.4) * fs / 1000.0)));
    cfg.postSamples = qMax(1, static_cast<int>(std::lround((m_postSpin ? m_postSpin->value() : 1.2) * fs / 1000.0)));
    cfg.tdmEnabled = m_tdmEnabled;
    cfg.tdmPair02 = m_tdmPair02;
    cfg.tdmAllPhases = m_tdmEnabled;
    cfg.tdmPhaseOffset = m_phaseOffset->currentData().toInt();
    cfg.guardTdmIdentity = m_tdmEnabled;
    return cfg;
}

void SpikePanel::updateLaneLabels() {
    const int lanes = laneCount();
    QVector<int> labels(lanes);
    QVector<int> visible;
    for (int i=0;i<lanes;++i)labels[i]=i;
    const int scope=m_observationSource->currentData().toInt();
    if(scope==SharedChannels)visible=sharedLanes();
    else if(scope==LocalChannels)visible=m_tdmEnabled?m_customTdm:m_customAdcs;
    else visible=labels;
    if (m_grid) {
        m_pagedGrid=m_tdmEnabled && (scope==AllChannels || visible.size()>kChannelsTotal);
        const bool fixed=scope==AllChannels || m_pagedGrid;
        m_slotPages->setVisible(m_pagedGrid);
        m_columnsSpin->setEnabled(!fixed);
        if(m_pagedGrid){
            const int page=m_slotPages->currentIndex();
            visible.erase(std::remove_if(visible.begin(),visible.end(),[page](int id){
                return spikepage::page(id/kTdmPhaseCount)!=page;
            }),visible.end());
            for(int i=0;i<lanes;++i)labels[i]=i/kTdmPhaseCount;
        }
        m_gridTitle->setText(m_tdmEnabled?QStringLiteral("TDM · 1024 路"):QStringLiteral("直采 · 256 ADC"));
        m_grid->setPlaceholderText(m_pagedGrid?QStringLiteral("本页没有选中的通道"):scope==SharedChannels?QStringLiteral("共享观察组中没有当前模式的通道"):
                                                       QStringLiteral("尚未选择显示通道"));
        m_grid->setArrayLayout(labels,visible,fixed,m_pagedGrid?m_slotPages->currentIndex():-1,
                               m_pagedGrid?m_phaseOffset->currentIndex():0);
        m_displayCount=visible.size();updateGridCaption();
    }
}

QString SpikePanel::laneName(int lane) const {
    const auto name=channelDisplayName(sourceChannelForLane(lane,m_tdmEnabled,m_phaseOffset->currentIndex()));
    return m_tdmEnabled?QStringLiteral("%1 · 编号 %2").arg(name).arg(lane):name;
}

bool SpikePanel::pickDisplayChannels() {
    const bool tdm=m_tdmEnabled;
    const int count=laneCount(), offset=m_phaseOffset->currentIndex();
    QVector<int> selection=tdm?m_customTdm:m_customAdcs;
    QDialog dlg(this);
    dlg.setObjectName("spikeChannelPicker");
    dlg.setWindowTitle(tdm?QStringLiteral("选择 TDM 检测通道"):QStringLiteral("选择 ADC 通道"));
    dlg.setMinimumSize(520,420);dlg.resize(760,540);
    auto *box=new QVBoxLayout(&dlg);
    auto *bar=new QHBoxLayout;
    auto *numbers=new QLineEdit; numbers->setObjectName("spikeChannelNumbers");
    numbers->setPlaceholderText(QStringLiteral("例如：0, 7, 28-31"));
    numbers->setAccessibleName(QStringLiteral("通道编号或范围"));
    bar->addWidget(new QLabel(tdm?QStringLiteral("检测编号"):QStringLiteral("ADC 编号")));bar->addWidget(numbers,1);
    auto *all=new QPushButton(QStringLiteral("全选")),*none=new QPushButton(QStringLiteral("清空"));
    all->setAutoDefault(false);none->setAutoDefault(false);
    bar->addWidget(all);bar->addWidget(none);box->addLayout(bar);
    auto *pages=slotPages("spikePickerPages");
    pages->setCurrentIndex(m_slotPages->currentIndex());
    auto *pageRow=new QWidget;
    auto *pageLayout=new QHBoxLayout(pageRow);pageLayout->setContentsMargins(0,0,0,0);
    pageLayout->addWidget(new QLabel(QStringLiteral("ADC 编号")));pageLayout->addWidget(pages,1);
    pageRow->setVisible(tdm);box->addWidget(pageRow);
    constexpr int cols=16;
    auto *table=new QTableWidget(tdm?3*spikepage::across:16,cols);
    table->setObjectName("spikeChannelChoices");
    table->setSelectionMode(QAbstractItemView::MultiSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->horizontalHeader()->setMinimumSectionSize(24);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->horizontalHeader()->hide();table->verticalHeader()->hide();
    table->verticalHeader()->setMinimumSectionSize(15);
    table->verticalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    auto rowFor=[tdm](int i){return tdm?(i/4/spikepage::across)*3+1+(i%4)/2:i/16;};
    auto colFor=[tdm](int i){return tdm?2*(i/4%spikepage::across)+i%2:i%16;};
    for(int i=0;i<kChannelsTotal;++i) {
        auto *item=new QTableWidgetItem(tdm?QStringLiteral("R%1").arg(i%4):QString::number(i));
        item->setTextAlignment(Qt::AlignCenter);
        table->setItem(rowFor(i),colFor(i),item);
        if(tdm && i%4==0){
            auto *title=new QTableWidgetItem;title->setFlags(Qt::ItemIsEnabled);
            title->setFont(QFont(QStringLiteral("Segoe UI"),9,QFont::Bold));
            title->setTextAlignment(Qt::AlignCenter);
            table->setSpan(rowFor(i)-1,colFor(i),1,2);
            table->setItem(rowFor(i)-1,colFor(i),title);
        }
    }
    box->addWidget(table,1);
    auto *footer=new QHBoxLayout;
    auto *summary=new QLabel;
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    auto *ok=buttons->button(QDialogButtonBox::Ok);
    ok->setText(QStringLiteral("应用选择"));ok->setDefault(true);
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    footer->addWidget(summary);footer->addStretch();footer->addWidget(buttons);box->addLayout(footer);
    auto pageLane=[&](int i){return tdm?(spikepage::firstAdc(pages->currentIndex())+i/4)*4+(i%4+offset)%4:i;};
    auto syncTable=[&]{
        const QSignalBlocker b(table);table->clearSelection();
        for(int i=0;i<kChannelsTotal;++i){
            auto *item=table->item(rowFor(i),colFor(i));const int id=pageLane(i);
            if(tdm && i%4==0){
                auto *title=table->item(rowFor(i)-1,colFor(i));
                title->setText(QStringLiteral("ADC %1").arg(id/4));
                title->setToolTip(QStringLiteral("选择或取消该 ADC 的四个槽"));
            }
            item->setToolTip(laneName(id));item->setSelected(selection.contains(id));
        }
    };
    connect(pages,&QTabBar::currentChanged,&dlg,syncTable);
    auto summaryText=[&]{summary->setText(QStringLiteral("已选 %1 / %2 路").arg(selection.size()).arg(count));ok->setEnabled(true);};
    connect(table,&QTableWidget::itemSelectionChanged,&dlg,[&]{
        QVector<bool> selected(count,false);
        for(int id:selection)selected[id]=true;
        for(int i=0;i<kChannelsTotal;++i)selected[pageLane(i)]=table->item(rowFor(i),colFor(i))->isSelected();
        selection.clear();for(int id=0;id<count;++id)if(selected[id])selection<<id;
        numbers->setText(rangeText(selection));summaryText();
    });
    connect(table,&QTableWidget::cellClicked,&dlg,[&](int row,int col){
        if(!tdm || row%3!=0)return;
        const int first=4*spikepage::adcAt(pages->currentIndex(),row/3,col/2);
        bool remove=true;
        for(int s=0;s<4;++s)remove &= selection.contains(first+s);
        for(int s=0;s<4;++s){
            selection.removeAll(first+s);
            if(!remove)selection<<first+s;
        }
        std::sort(selection.begin(),selection.end());
        syncTable();numbers->setText(rangeText(selection));summaryText();
    });
    connect(numbers,&QLineEdit::textEdited,&dlg,[&](const QString &s){
        if(!parseRanges(s,count,selection)){
            summary->setText(QStringLiteral("请输入 0–%1 内的编号或范围").arg(count-1));
            ok->setEnabled(false);return;
        }
        syncTable();summaryText();
    });
    connect(none,&QPushButton::clicked,&dlg,[&]{selection.clear();numbers->clear();syncTable();summaryText();});
    connect(all,&QPushButton::clicked,&dlg,[&]{
        selection.resize(count);for(int i=0;i<count;++i)selection[i]=i;
        numbers->setText(rangeText(selection));syncTable();summaryText();
    });
    connect(buttons,&QDialogButtonBox::accepted,&dlg,&QDialog::accept);
    connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);
    syncTable();numbers->setText(rangeText(selection));summaryText();
    if(dlg.exec()!=QDialog::Accepted)return false;
    if(tdm!=m_tdmEnabled || (tdm && offset!=m_phaseOffset->currentIndex())){
        setStatus(QStringLiteral("采样模式或偏移已改变，本次选择未应用"),"warn");return false;
    }
    (tdm?m_customTdm:m_customAdcs)=selection;
    if(selection.size()<=128)(tdm?m_eleGroup:m_adcGroup)=selection;
    {const QSignalBlocker b(m_observationSource);m_observationSource->setCurrentIndex(LocalChannels);}
    m_watchShared=false;applyObservationGroup();scheduleSaveConfig();
    return true;
}
void SpikePanel::updateTriggerSummary(const QVector<qint64> &counts){
    if(!m_triggered)return;
    if(m_grid)m_grid->setTriggerCounts(counts);
    if(counts.isEmpty()){++m_triggerRevision;m_triggered->menu()->close();}
    QVector<int> hits;
    int pages[spikepage::pages]={};
    for(int i=0;i<counts.size();++i)if(counts[i]>0){
        hits<<i;
        if(m_tdmEnabled && i<1024)++pages[spikepage::page(i/4)];
    }
    const int n=qMin(4,int(hits.size()));
    std::partial_sort(hits.begin(),hits.begin()+n,hits.end(),[&](int a,int b){
        return counts[a]!=counts[b]?counts[a]>counts[b]:
            (m_tdmEnabled?observationToRelativeId(a)<observationToRelativeId(b):a<b);
    });
    m_triggered->setEnabled(!hits.isEmpty());m_triggered->setVisible(!hits.isEmpty());
    m_triggered->setText(QStringLiteral("全部 %1 路").arg(hits.size()));
    m_triggerLabel->setText(n?QStringLiteral("触发通道"):m_running?QStringLiteral("检测中 · 尚无触发"):QStringLiteral("检测未启动"));
    m_triggerShortcuts->setChannels(hits,counts,m_tdmEnabled,m_phaseOffset->currentIndex(),m_triggerRevision);
    for(int i=0;i<spikepage::pages;++i){
        const auto label=QStringLiteral("ADC %1–%2").arg(spikepage::firstAdc(i)).arg(spikepage::firstAdc(i+1)-1)
            +(pages[i]?QStringLiteral(" · %1 路").arg(pages[i]):QString());
        if(m_slotPages->tabText(i)!=label)m_slotPages->setTabText(i,label);
    }
}

void SpikePanel::populateTriggerMenu(){
    auto *menu=m_triggered->menu();menu->clear();
    QVector<qint64> counts;m_store.snapshotStats(&counts,nullptr,nullptr);
    QVector<int> lanes;
    for(int i=0;i<counts.size();++i)if(counts[i])lanes<<i;
    std::stable_sort(lanes.begin(),lanes.end(),[&](int a,int b){return counts[a]>counts[b];});
    const quint64 revision=m_triggerRevision;
    QMap<int,QMenu*> groups;
    for(int lane:lanes){
        auto *group=menu;
        if(lanes.size()>32){
            const int first=lane/32*32,phases=m_tdmEnabled?4:1;
            if(!groups.contains(first))groups[first]=menu->addMenu(
                QStringLiteral("ADC %1–%2").arg(first/phases).arg((first+31)/phases));
            group=groups[first];
        }
        const auto id=sourceChannelForLane(lane,m_tdmEnabled,m_phaseOffset->currentIndex());
        auto *a=group->addAction(QStringLiteral("%1　%2 次").arg(channelDisplayName(id)).arg(counts[lane]));
        a->setData(lane);
        connect(a,&QAction::triggered,this,[this,lane,revision]{
            openTriggeredLane(lane,revision);
        });
    }
}

void SpikePanel::openTriggeredLane(int lane,quint64 revision){
    if(revision!=m_triggerRevision || !m_store.totalSpikes(lane))return;
    focusRelativeChannel(m_tdmEnabled?observationToRelativeId(lane):lane,m_tdmEnabled);
    showLaneDetail(lane);
}

void SpikePanel::updateGridCaption(){
    QString caption=m_pagedGrid?QStringLiteral("本页 %1 路 · 上 R0/R1，下 R2/R3").arg(m_displayCount):
                                QStringLiteral("%1 / %2 路").arg(m_displayCount).arg(laneCount());
    const bool selected=m_selectedLane>=0 && m_selectedLane<laneCount() && m_grid->displaysLane(m_selectedLane);
    if (m_pinSelected)m_pinSelected->setEnabled(selected);
    if(selected)
        caption+=QStringLiteral("   选中：")+laneName(m_selectedLane);
    m_gridCaption->setText(caption);
}

QMap<int, double> &SpikePanel::activeThresholdOverrides() {
    return m_tdmEnabled ? m_tdmThresholdOverridesUv
                        : m_adcThresholdOverridesUv;
}

const QMap<int, double> &SpikePanel::activeThresholdOverrides() const {
    return m_tdmEnabled ? m_tdmThresholdOverridesUv
                        : m_adcThresholdOverridesUv;
}

int SpikePanel::thresholdKeyForLane(int lane) const {
    return lane;
}

void SpikePanel::showLaneDetail(int lane) {
    if (!m_detailWindow || lane < 0 || lane >= laneCount()) return;
    m_selectedLane = lane;
    updateGridCaption();
    m_grid->setSelectedLane(lane);

    const QMap<int, double> &overrides = activeThresholdOverrides();
    const int thresholdKey = thresholdKeyForLane(lane);
    const bool overrideEnabled = overrides.contains(thresholdKey);
    double magnitudeUv = overrides.value(thresholdKey, 0.0);
    if (!overrideEnabled) {
        magnitudeUv = std::abs(m_store.threshold(lane)) * 1e6;
        if (magnitudeUv <= 0.0 &&
            m_threshModeCombo->currentData().toInt() == 1) {
            magnitudeUv = m_threshSpin->value();
        }
    }
    if (magnitudeUv <= 0.0) magnitudeUv = 50.0;

    const QString name = laneName(lane);
    const bool negative =
        m_polarityCombo && m_polarityCombo->currentData().toInt() == 1;
    m_detailWindow->setLane(lane, name, overrideEnabled, magnitudeUv, negative);
    m_detailWindow->setContinuousIdentity(thresholdKeyForLane(lane));
    m_detailWindow->setDisplayOptions(
        m_detailYScaleUv, m_detailAutoScale, m_detailFade,
        m_detailOverlayCount);
    m_detailWindow->show();
    if (m_worker) m_worker->setObservedLane(lane);
    emit channelFocused(thresholdKeyForLane(lane), m_tdmEnabled);
    m_detailWindow->raise();
    m_detailWindow->activateWindow();
}

void SpikePanel::setLaneThresholdOverride(int lane, bool enabled,
                                          double magnitudeUv) {
    if (lane < 0 || lane >= laneCount() || !std::isfinite(magnitudeUv)) return;
    magnitudeUv = qBound(1.0, magnitudeUv, 5000.0);
    QMap<int, double> &overrides = activeThresholdOverrides();
    const int thresholdKey = thresholdKeyForLane(lane);
    if (enabled) {
        overrides.insert(thresholdKey, magnitudeUv);
    } else {
        overrides.remove(thresholdKey);
    }

    if (m_worker) {
        const bool negative =
            m_polarityCombo && m_polarityCombo->currentData().toInt() == 1;
        const double thresholdV =
            (negative ? -magnitudeUv : magnitudeUv) * 1e-6;
        m_worker->setLaneThresholdOverride(lane, enabled, thresholdV);
    }
    scheduleSaveConfig();
}

bool SpikePanel::usingSharedGroup() const {
    return m_sharedObservation && m_watchShared;
}
QVector<int> SpikePanel::displayedObservationGroup() const {
    if(!usingSharedGroup())return m_tdmEnabled?m_eleGroup:m_adcGroup;
    return sharedLanes();
}
QVector<int> SpikePanel::sharedLanes() const {
    if(!m_sharedObservation)return {};
    auto ids=m_sharedObservation->adcs(m_tdmEnabled);
    if(!m_tdmEnabled)return ids;
    QVector<int> lanes;
    for(int adc:ids)for(int slot:m_sharedObservation->slotsFor(adc,m_tdmPair02))
        lanes<<relativeToObservationId(adc*4+slot);
    return lanes;
}
void SpikePanel::applyObservationGroup(){
    if(!m_observation)return;
    const bool shared=usingSharedGroup();
    m_observation->setSharedMode(shared);
    const auto ids=displayedObservationGroup();
    const bool overLimit=ids.size()>128;
    updateObservationSource();
    m_observation->setGroup(overLimit?QVector<int>{}:ids,m_tdmEnabled);
    if(m_worker)m_worker->setObservationGroup(m_observation->isVisible()?m_observation->group():QVector<int>{});
    updateLaneLabels();
    updateTdmControls();
    if(overLimit)m_observation->setStatus(QStringLiteral("所选 %1 路，独立观察窗上限 128 路；主图仍显示完整选择").arg(ids.size()));
    else if(usingSharedGroup() && ids.isEmpty())m_observation->setStatus(QStringLiteral("共享组无当前模式通道"));
    else if(!shared && m_observationSource->currentData().toInt()==LocalChannels) {
        const auto count=m_tdmEnabled?m_customTdm.size():m_customAdcs.size();
        if(count>128)m_observation->setStatus(QStringLiteral("主图已选 %1 路；观察窗使用独立名单（最多 128 路）").arg(count));
    }
}
void SpikePanel::setSharedObservationGroup(ObservationGroup *group){
    if (m_sharedObservation) disconnect(m_sharedObservation,nullptr,this,nullptr);
    m_sharedObservation=group;
    static_cast<QStandardItemModel*>(m_observationSource->model())->item(SharedChannels)->setEnabled(group!=nullptr);
    if(group) connect(group,&ObservationGroup::changed,this,&SpikePanel::applyObservationGroup);
    else if(m_observationSource->currentData().toInt()==SharedChannels)m_observationSource->setCurrentIndex(AllChannels);
    applyObservationGroup();
}
void SpikePanel::followSharedObservation(){m_watchShared=true;applyObservationGroup();}
void SpikePanel::focusRelativeChannel(int id,bool tdm){
    if(tdm!=m_tdmEnabled || id<0 || id>=laneCount())return;
    m_selectedLane=tdm?relativeToObservationId(id):id;
    if(tdm && m_pagedGrid)m_slotPages->setCurrentIndex(spikepage::page(id/kTdmPhaseCount));
    m_grid->setSelectedLane(m_selectedLane);
    updateGridCaption();
    m_observation->focusChannel(m_selectedLane);
}

void SpikePanel::observeChannel(int id, bool tdm) {
    if (id < 0 || id >= (tdm ? 1024 : 256)) return;
    if(m_tdmEnabled!=tdm){if(m_hub&&m_hub->tdmContext())m_hub->tdmContext()->setEnabled(tdm);else applyTdmState(tdm,true);}
    auto ids=m_tdmEnabled?m_eleGroup:m_adcGroup;if(!ids.contains(id)&&ids.size()<128)ids<<id;
    setObservationGroup(ids);m_selectedLane=id;showObservationGroup();
}

void SpikePanel::setObservationGroup(const QVector<int> &ids){
    QVector<int> valid;for(int id:ids)if(id>=0&&id<laneCount()&&!valid.contains(id)&&valid.size()<128)valid<<id;
    if(m_tdmEnabled)m_eleGroup=valid;else m_adcGroup=valid;
    m_watchShared=false;
    applyObservationGroup();scheduleSaveConfig();
}
void SpikePanel::showObservationGroup(){
    m_observation->show();applyObservationGroup();m_observation->raise();
    if(!m_running)startDetection();
    else m_refreshTimer.start();
}
void SpikePanel::updateObservationSource(){if(!m_observation)return;const auto cfg=currentConfig();m_observation->setPhaseOffset(cfg.tdmPhaseOffset);m_observation->setSource(&m_store,procSampleRate(),cfg.preSamples,m_yScaleSpin->value());m_observation->setStatus(m_tdmEnabled?m_phaseStatus->text():QStringLiteral("ADC观察组 · 与右侧检测使用同一滤后输入等效数据"));}
int SpikePanel::relativeToObservationId(int id) const{return id/4*4+(id%4+m_phaseOffset->currentIndex())%4;}
int SpikePanel::observationToRelativeId(int id) const{return id/4*4+(id%4-m_phaseOffset->currentIndex()+4)%4;}
void SpikePanel::invalidatePhase(const QString &reason){
    if(!m_phaseConfirmed)return;{const QSignalBlocker b(m_phaseConfirmed);m_phaseConfirmed->setChecked(false);}
    m_phaseStatus->setText(reason);
    if(m_tdmEnabled){m_refreshTimer.stop();m_running=false;stopWorker();clearAll();
        setStatus(QStringLiteral("检测未启动：")+reason,"warn");
        if(m_observation){m_observation->clearData();m_observation->setStatus(reason);}}
}

void SpikePanel::startDetection() {
    updateTdmControls();
    if(m_tdmEnabled&&!m_phaseConfirmed->isChecked()){setStatus(QStringLiteral("TDM相位未确认：请核对已知输入及偏移后启用"),"warn");if(m_observation)m_observation->setStatus(m_phaseStatus->text());return;}
    if (m_running || !m_hub) return;
    if (!m_hub->isRunning()) {
        setStatus(QStringLiteral("状态: 会话未运行 — 请先在顶部开始接收或加载 BIN"), "warn");
        return;
    }
    if (!stopWorker()) {
        setStatus(QStringLiteral("状态: 上一轮检测线程尚未退出，请稍候重试"), "error");
        return;
    }

    const SpikeDetectConfig cfg = currentConfig();
    const int lanes = laneCount();
    const int len = cfg.preSamples + cfg.postSamples + 1;
    const int requestedRetention = m_retainSpin ? m_retainSpin->value() : 200;
    if (!m_store.configure(lanes, len, requestedRetention)) {
        setStatus(QStringLiteral("状态: Spike 留存内存不足，请缩短窗口或降低采样率"), "error");
        return;
    }
    m_store.resetTimeline(m_hub->timelineEpoch());
    updateObservationSource();
    if (m_retainSpin && m_store.capacity() < requestedRetention) {
        const QSignalBlocker blocker(m_retainSpin);
        m_retainSpin->setMinimum(1);
        m_retainSpin->setValue(m_store.capacity());
        m_retainSpin->setToolTip(QStringLiteral("已按 128 MiB 留存内存上限调整条数"));
        scheduleSaveConfig();
    }
    m_lastCounts.fill(0, lanes);
    m_rates.fill(0.0, lanes);
    updateLaneLabels();
    m_grid->setTimebase(procSampleRate(), cfg.preSamples);
    m_grid->setStore(&m_store);
    if (m_detailWindow) {
        m_detailWindow->setStore(&m_store);
        m_detailWindow->setTimebase(procSampleRate(), cfg.preSamples);
    }
    m_grid->setColumns(m_columnsSpin ? m_columnsSpin->value() : 0);
    m_grid->setYFullScaleMicrovolts(m_yScaleSpin ? m_yScaleSpin->value() : 200.0);
    m_grid->setAutoScale(m_autoScaleCheck && m_autoScaleCheck->isChecked());
    m_grid->setFadeEnabled(m_fadeCheck && m_fadeCheck->isChecked());
    if (m_detailWindow) {
        m_detailWindow->setDisplayOptions(
            m_detailYScaleUv, m_detailAutoScale, m_detailFade,
            m_detailOverlayCount);
    }

    m_framesProcessed = 0;
    m_stopFlag = std::make_unique<std::atomic_bool>(false);
    m_rawQueue->clear();
    const qint64 initialFrame = m_hub->addSubscriberWithFrameOrigin(m_rawQueue);

    m_worker = new SpikeDetectWorker(m_rawQueue,
                                     &m_store,
                                     m_stopFlag.get(),
                                     cfg,
                                     m_hub->timelineEpochCounter(),
                                     m_hub->referenceModeCounter(),
                                     initialFrame,
                                      this, m_hub->timelineFrameOriginCounter());
    SpikeDetectWorker *const active = m_worker;
    connect(active,&SpikeDetectWorker::processingReset,this,[this,active](quint64 epoch){
        if(m_worker!=active || !m_hub || epoch!=m_hub->timelineEpoch())return;
        m_lastCounts.fill(0);updateTriggerSummary({});
        m_grid->clearTraces();m_observation->clearData();
        if(m_detailWindow)m_detailWindow->clearTraces();
    });
    const auto ids=m_observation->group();
    active->setObservationGroup(m_observation->isVisible()?ids:QVector<int>{});
    connect(active,&SpikeDetectWorker::groupSamples,this,[this,active](const QVector<int> &ids,quint64 epoch,const QVector<QVector<double>> &samples){if(m_worker==active&&m_hub&&epoch==m_hub->timelineEpoch())m_observation->append(ids,samples);});
    connect(active,&SpikeDetectWorker::phaseFault,this,[this,active](const QString &reason){if(m_worker==active)invalidatePhase(reason);});
    if (m_detailWindow && m_detailWindow->isVisible()) active->setObservedLane(m_selectedLane);
    connect(active, &SpikeDetectWorker::observedSamples, this, [this,active](int lane, quint64 epoch, const QVector<double> &samples) {
        if (m_worker == active && m_hub && epoch == m_hub->timelineEpoch() && m_detailWindow)
            m_detailWindow->appendContinuous(lane, samples);
    });
    connect(m_worker, &SpikeDetectWorker::framesProcessed, this,
            [this, active](qint64 frames) {
        if (m_worker != active) return;  // stale worker's queued signal
        m_framesProcessed += frames;
    });
    const bool negative = cfg.proc.negativePolarity;
    const QMap<int, double> &overrides = activeThresholdOverrides();
    for (int lane = 0; lane < lanes; ++lane) {
        const auto it = overrides.constFind(thresholdKeyForLane(lane));
        if (it == overrides.cend()) continue;
        const double thresholdV =
            (negative ? -it.value() : it.value()) * 1e-6;
        m_worker->setLaneThresholdOverride(lane, true, thresholdV);
    }
    m_worker->start();

    m_rateTimer.start();
    m_running = true;
    updateTriggerSummary({});
    m_refreshTimer.start();
    setStatus(QStringLiteral("状态: 检测中 (%1 电极，输入等效 %2×)")
                  .arg(lanes)
                  .arg(cfg.inputGain, 0, 'f', 0),
              "ok");
}

bool SpikePanel::stopWorker() {
    if (m_hub) {
        m_hub->removeSubscriber(m_rawQueue);
    }
    if (m_stopFlag) m_stopFlag->store(true);
    if (m_rawQueue) m_rawQueue->wakeAll();
    if (!m_worker) return true;
    // The worker's queue pop times out after 200ms; wait past that before
    // giving up so we never rebuild its stop flag underneath a live thread.
    if (!m_worker->wait(800)) {
        m_rawQueue->wakeAll();
        if (!m_worker->wait(400)) {
            return false;
        }
    }
    m_worker->deleteLater();
    m_worker = nullptr;
    return true;
}

void SpikePanel::restartDetection() {
    if (!m_running) return;
    m_refreshTimer.stop();
    m_running = false;
    if (!stopWorker()) {
        setStatus(QStringLiteral("状态: 检测线程停止超时，请稍候重试"), "error");
        return;
    }
    startDetection();
}

void SpikePanel::clearAll() {
    if(m_observation)m_observation->clearData();
    m_store.clear();
    updateTriggerSummary({});
    const int lanes = laneCount();
    m_lastCounts.fill(0, lanes);
    m_rates.fill(0.0, lanes);
    if (m_grid) m_grid->clearTraces();
    if (m_detailWindow) m_detailWindow->clearTraces();
}

void SpikePanel::refresh() {
    if (!m_running) return;
    if(m_observation)m_observation->refresh();
    if (!m_paused) {
        m_grid->pullNewSnippets();
        if (m_detailWindow) m_detailWindow->pullNewSnippets();
    }

    QVector<qint64> totals;
    QVector<double> thresholds;
    QVector<double> rms;
    m_store.snapshotStats(&totals, &thresholds, &rms);

    const double elapsed = m_rateTimer.isValid() ? m_rateTimer.elapsed() / 1000.0 : 0.0;
    if (elapsed >= 0.5) {
        m_rateTimer.restart();
        if (m_lastCounts.size() != totals.size()) m_lastCounts.fill(0, totals.size());
        if (m_rates.size() != totals.size()) m_rates.fill(0.0, totals.size());
        qint64 grandTotal = 0;
        int activeLanes = 0;
        for (int i = 0; i < totals.size(); ++i) {
            const qint64 delta = qMax<qint64>(0, totals[i] - m_lastCounts[i]);
            m_lastCounts[i] = totals[i];
            // Light smoothing so the per-cell readout does not flicker.
            m_rates[i] = 0.5 * m_rates[i] + 0.5 * (delta / elapsed);
            grandTotal += totals[i];
            if (m_rates[i] >= 1.0) ++activeLanes;
        }
        m_grid->setRates(m_rates);
        updateTriggerSummary(totals);
        setStatus(QStringLiteral("检测中  ·  帧 %1  ·  累计 Spike %2  ·  活跃电极 %3 / %4")
                      .arg(QLocale().toString(qlonglong(m_framesProcessed)))
                      .arg(QLocale().toString(qlonglong(grandTotal)))
                      .arg(activeLanes)
                      .arg(totals.size()),
                  "ok");
    }
    m_grid->setThresholds(thresholds);
    if (m_detailWindow && m_detailWindow->isVisible()) {
        m_detailWindow->updateData(totals, thresholds, rms, m_rates);
    }
}

void SpikePanel::setSessionHub(SessionHub *hub) {
    m_hub = hub;
    if (!m_hub) return;
    connect(m_hub,&SessionHub::phaseRotationSuspected,this,[this](const QJsonObject &event){
        if(m_tdmEnabled)invalidatePhase(QStringLiteral("多ADC四相DC疑似同步换位 +%1，帧 %2；人工映射已失效")
            .arg(event.value("delta").toInt()).arg(event.value("source_frame").toDouble(),0,'f',0));
    });
    if (TdmContext *tdm = m_hub->tdmContext()) {
        applyTdmState(tdm->enabled(), tdm->pair02());
        connect(tdm, &TdmContext::changed, this, &SpikePanel::applyTdmState);
    }
    connect(m_hub, &SessionHub::connectionStateChanged, this, [this](bool connected) {
        if(m_tdmEnabled)invalidatePhase(connected?QStringLiteral("采集连接已建立，请核对本次TDM映射"):QStringLiteral("连接已断开，相位确认已失效"));
        if(connected&&!m_tdmEnabled&&m_observation&&m_observation->isVisible()&&!m_running)startDetection();
        if (connected && m_detailWindow && m_detailWindow->isVisible() && m_detailWindow->isPinned() && !m_running) startDetection();
        if (!connected && m_running) {
            m_refreshTimer.stop();
            m_running=false;
            stopWorker();
            if (m_detailWindow && m_detailWindow->isPinned()) m_detailWindow->setPinned(false);
            setStatus(QStringLiteral("状态: 采集连接已断开"), "warn");
        }
    });
    connect(m_hub, &SessionHub::timelineReset, this, [this](quint64 epoch, qint64) {
        if(m_tdmEnabled)invalidatePhase(QStringLiteral("采集/回放时间线已改变，请重新核对相位"));
        // A seek/reset invalidates the retained waveforms' alignment.
        m_store.resetTimeline(epoch);
        clearAll();
    });
}

void SpikePanel::updateFrequencyLimits(){
    if(!m_hpSpin || !m_lowpassValue)return;
    const double upper=std::min(6000.0,std::floor(procSampleRate()*0.45*1000)/1000);
    const QSignalBlocker blocker(m_hpSpin);
    m_hpSpin->setRange(0.1,upper-std::min(.1,(upper-.1)/2));
    m_lowpassValue->setText(QStringLiteral("%1 Hz").arg(upper,0,'g',10));
}
void SpikePanel::updateTdmControls() {
    updateFrequencyLimits();
    const QSignalBlocker checkBlock(m_tdmCheck), pairBlock(m_tdmPhaseCombo);
    m_tdmCheck->setChecked(m_tdmEnabled);
    m_tdmPhaseCombo->setCurrentIndex(m_tdmPair02 ? 0 : 1);
    m_tdmPhaseCombo->setEnabled(m_tdmEnabled);
    m_tdmPhaseCombo->setVisible(m_tdmEnabled && m_observationSource &&
        m_observationSource->currentData().toInt()==SharedChannels);
    m_tdmPhaseCombo->setToolTip(QStringLiteral("共享组中的整路 ADC 按此槽对展开；全部通道始终包含四槽。"));
    if(m_phaseOffset)m_phaseOffset->setEnabled(m_tdmEnabled);
    if(m_phaseConfirmed)m_phaseConfirmed->setEnabled(m_tdmEnabled);
    if(m_phaseStatus)m_phaseStatus->setVisible(m_tdmEnabled);
    if(m_phaseBar)m_phaseBar->setVisible(m_tdmEnabled);
    m_tdmRateLabel->setText(m_tdmEnabled
        ? QStringLiteral("256 ADC × 4 槽 · 每槽 %1 Hz").arg(procSampleRate(),0,'g',10)
        : QStringLiteral("256 ADC 通道 · 每通道 %1 Hz").arg(procSampleRate(), 0, 'g', 10));
}

void SpikePanel::applyTdmState(bool enabled, bool pair02) {
    if(m_tdmEnabled==enabled && m_tdmPair02!=pair02){m_tdmPair02=pair02;updateTdmControls();applyObservationGroup();return;}
    const bool changed = m_tdmEnabled != enabled || m_tdmPair02 != pair02;
    m_tdmEnabled = enabled;
    if(changed && m_slotPages){const QSignalBlocker b(m_slotPages);m_slotPages->setCurrentIndex(0);}
    m_tdmPair02 = pair02;
    updateTdmControls();
    if (!changed) return;
    invalidatePhase(QStringLiteral("模式已改变，TDM映射需重新核对"));
    applyObservationGroup();
    m_selectedLane = -1;
    if (m_grid) m_grid->setSelectedLane(-1);
    if (m_detailWindow) m_detailWindow->hide();
    if (m_running) restartDetection();
    else {
        clearAll();
        const auto cfg = currentConfig();
        m_store.configure(laneCount(), cfg.preSamples + cfg.postSamples + 1, m_retainSpin->value());
        updateLaneLabels();
        m_grid->setTimebase(procSampleRate(), cfg.preSamples);
        m_grid->setStore(&m_store);
    }
    if (!isVisible() && m_running && (!m_detailWindow || !m_detailWindow->isVisible())) onDeactivated();
}

void SpikePanel::onActivated() {
    updateTdmControls();
    if (m_running) m_refreshTimer.start();
    if (m_hub && m_hub->isRunning() && !m_running) {
        startDetection();
    }
}

void SpikePanel::onDeactivated() {
    if(m_observation && m_observation->isVisible()) return;
    if(m_detailWindow && m_detailWindow->isVisible() && m_detailWindow->isPinned()) return;
    if(m_detailWindow) m_detailWindow->hide();
    // Detection belongs to the session. A hidden page needs no repaints.
    m_refreshTimer.stop();
}

void SpikePanel::shutdown() {
    if (m_saveTimer.isActive()) {
        m_saveTimer.stop();
        saveConfig();
    }
    m_refreshTimer.stop();
    m_running = false;
    if (m_detailWindow) m_detailWindow->hide();
    if (!stopWorker()) {
        // Never let the page be destroyed with a live thread reading its stop
        // flag and queue: join unconditionally.
        if (m_stopFlag) m_stopFlag->store(true);
        if (m_rawQueue) m_rawQueue->wakeAll();
        if (m_worker) {
            m_worker->wait();
            m_worker->deleteLater();
            m_worker = nullptr;
        }
    }
}

void SpikePanel::setWaveTheme(const QMap<QString, QString> &palette) {
    if(m_triggerShortcuts && palette.contains("plotBg")){
        m_triggerShortcuts->background=QColor(palette.value("plotBg"));
        if(!m_lastCounts.isEmpty())updateTriggerSummary(m_lastCounts);
    }
    if(m_observation)m_observation->setWaveTheme(palette);
    if (m_grid) m_grid->setThemePalette(palette);
    if (m_detailWindow) m_detailWindow->setWaveTheme(palette);
}

void SpikePanel::setStatus(const QString &text, const char *state) {
    QString quiet = text;
    if (quiet.startsWith(QStringLiteral("状态: "))) quiet.remove(0, 4);
    quiet.replace(QStringLiteral(" | "), QStringLiteral("  ·  "));
    setStatusLine(m_status, quiet, state);
}

void SpikePanel::scheduleSaveConfig() {
    if (m_loadingConfig) return;
    m_saveTimer.start();
}

void SpikePanel::loadConfig() {
    if (!m_cfgMgr) return;
    m_loadingConfig = true;
    const ConfigSection sec = m_cfgMgr->load().value(QStringLiteral("SpikePanel"));
    auto readInt = [&](const QString &key, int fallback) {
        bool ok = false;
        const int v = sec.value(key).toInt(&ok);
        return ok ? v : fallback;
    };
    auto readDouble = [&](const QString &key, double fallback) {
        bool ok = false;
        const double v = sec.value(key).toDouble(&ok);
        return ok ? v : fallback;
    };
    const double configuredGain = readDouble(QStringLiteral("input_gain"), 60.0);
    int gainIndex = m_gainCombo->findData(configuredGain);
    if (gainIndex < 0) {
        gainIndex = std::abs(configuredGain - 180.0) <
                            std::abs(configuredGain - 60.0)
                        ? m_gainCombo->findData(180.0)
                        : m_gainCombo->findData(60.0);
    }
    m_gainCombo->setCurrentIndex(qMax(0, gainIndex));
    const double inputGain =
        qMax(1.0, m_gainCombo->currentData().toDouble());
    const bool migrateThresholdUnits =
        sec.value(QStringLiteral("threshold_units")).trimmed() !=
        QStringLiteral("input_referred");
    const int mode = readInt(QStringLiteral("threshold_mode"), 0);
    m_threshModeCombo->setCurrentIndex(m_threshModeCombo->findData(mode));
    m_threshSpin->setSuffix(mode == 1 ? QStringLiteral(" µV") : QStringLiteral(" ×RMS"));
    double thresholdValue =
        readDouble(QStringLiteral("threshold_value"), mode == 1 ? 50.0 : 4.0);
    if (migrateThresholdUnits && mode == 1) {
        thresholdValue /= inputGain;
    }
    m_threshSpin->setValue(thresholdValue);
    const int pol = readInt(QStringLiteral("polarity"), 1);
    m_polarityCombo->setCurrentIndex(m_polarityCombo->findData(pol));
    {const QSignalBlocker b(m_filterDesign);m_filterDesign->setCurrentIndex(readInt("bandpass_implementation",0)==1?1:0);}
    m_hpSpin->setValue(readDouble(QStringLiteral("highpass_hz"), 250));
    const int notch = readInt(QStringLiteral("notch_hz"), 0);
    m_notchCombo->setCurrentIndex(qMax(0, m_notchCombo->findData(notch)));
    m_preSpin->setValue(readDouble(QStringLiteral("pre_ms"), 0.4));
    m_postSpin->setValue(readDouble(QStringLiteral("post_ms"), 1.2));
    m_retainSpin->setValue(readInt(QStringLiteral("retain"), 200));
    m_yScaleSpin->setValue(readDouble(QStringLiteral("y_scale_uv"), 200.0));
    m_autoScaleCheck->setChecked(readInt(QStringLiteral("auto_scale"), 0) != 0);
    m_fadeCheck->setChecked(readInt(QStringLiteral("fade"), 1) != 0);
    m_columnsSpin->setValue(readInt(QStringLiteral("columns"), 0));
    m_detailYScaleUv =
        readDouble(QStringLiteral("detail_y_scale_uv"), m_yScaleSpin->value());
    m_detailAutoScale =
        readInt(QStringLiteral("detail_auto_scale"),
                m_autoScaleCheck->isChecked() ? 1 : 0) != 0;
    m_detailFade =
        readInt(QStringLiteral("detail_fade"),
                m_fadeCheck->isChecked() ? 1 : 0) != 0;
    m_detailOverlayCount =
        qBound(10, readInt(QStringLiteral("detail_overlay_count"), 100), 2000);
    if (m_detailWindow) {
        m_detailWindow->setDisplayOptions(
            m_detailYScaleUv, m_detailAutoScale, m_detailFade,
            m_detailOverlayCount);
    }
    m_adcThresholdOverridesUv = parseThresholdOverrides(
        sec.value(QStringLiteral("threshold_overrides_adc")));
    m_tdmThresholdOverridesUv = parseThresholdOverrides(
        sec.value(QStringLiteral("threshold_overrides_tdm")));
    if (migrateThresholdUnits) {
        for (auto it = m_adcThresholdOverridesUv.begin();
             it != m_adcThresholdOverridesUv.end(); ++it) {
            it.value() /= inputGain;
        }
        for (auto it = m_tdmThresholdOverridesUv.begin();
             it != m_tdmThresholdOverridesUv.end(); ++it) {
            it.value() /= inputGain;
        }
    }
    auto parseGroup=[](const QString &s,int max){QVector<int> ids;parseRanges(s,max,ids);return ids;};
    m_adcGroup=parseGroup(sec.value("observation_adc"),256);m_eleGroup=parseGroup(sec.value("observation_ele"),1024);
    m_customAdcs=parseGroup(sec.value("grid_adc",sec.value("observation_adc")),256);
    m_customTdm=parseGroup(sec.value("grid_tdm",sec.value("observation_ele")),1024);
    {const QSignalBlocker b(m_phaseOffset);m_phaseOffset->setCurrentIndex(qBound(0,sec.value("observation_phase_offset","0").toInt(),3));}
    applyObservationGroup();
    m_loadingConfig = false;
    if (migrateThresholdUnits) {
        saveConfig();
    }
}

void SpikePanel::saveConfig() const {
    if (!m_cfgMgr) return;
    ConfigMap cfg = m_cfgMgr->load();
    ConfigSection &sec = cfg[QStringLiteral("SpikePanel")];
    auto groupText=[](const QVector<int> &ids){QStringList list;for(int id:ids)list<<QString::number(id);return list.join(',');};
    sec["observation_adc"]=groupText(m_adcGroup);sec["observation_ele"]=groupText(m_eleGroup);sec["observation_phase_offset"]=QString::number(m_phaseOffset->currentIndex());
    sec["grid_adc"]=rangeText(m_customAdcs);sec["grid_tdm"]=rangeText(m_customTdm);
    sec[QStringLiteral("input_gain")] =
        QString::number(m_gainCombo->currentData().toDouble(), 'f', 0);
    sec[QStringLiteral("threshold_units")] =
        QStringLiteral("input_referred");
    sec[QStringLiteral("threshold_mode")] = QString::number(m_threshModeCombo->currentData().toInt());
    sec[QStringLiteral("threshold_value")] = QString::number(m_threshSpin->value());
    sec[QStringLiteral("polarity")] = QString::number(m_polarityCombo->currentData().toInt());
    sec["bandpass_implementation"]=QString::number(m_filterDesign->currentIndex());
    sec[QStringLiteral("highpass_hz")] = QString::number(m_hpSpin->value());
    sec[QStringLiteral("notch_hz")] = QString::number(m_notchCombo->currentData().toInt());
    sec[QStringLiteral("pre_ms")] = QString::number(m_preSpin->value());
    sec[QStringLiteral("post_ms")] = QString::number(m_postSpin->value());
    sec[QStringLiteral("retain")] = QString::number(m_retainSpin->value());
    sec[QStringLiteral("y_scale_uv")] = QString::number(m_yScaleSpin->value());
    sec[QStringLiteral("auto_scale")] = m_autoScaleCheck->isChecked() ? QStringLiteral("1") : QStringLiteral("0");
    sec[QStringLiteral("fade")] = m_fadeCheck->isChecked() ? QStringLiteral("1") : QStringLiteral("0");
    sec[QStringLiteral("columns")] = QString::number(m_columnsSpin->value());
    sec[QStringLiteral("detail_y_scale_uv")] =
        QString::number(m_detailYScaleUv);
    sec[QStringLiteral("detail_auto_scale")] =
        m_detailAutoScale ? QStringLiteral("1") : QStringLiteral("0");
    sec[QStringLiteral("detail_fade")] =
        m_detailFade ? QStringLiteral("1") : QStringLiteral("0");
    sec[QStringLiteral("detail_overlay_count")] =
        QString::number(m_detailOverlayCount);
    sec[QStringLiteral("threshold_overrides_adc")] =
        serializeThresholdOverrides(m_adcThresholdOverridesUv);
    sec[QStringLiteral("threshold_overrides_tdm")] =
        serializeThresholdOverrides(m_tdmThresholdOverridesUv);
    m_cfgMgr->save(cfg);
}

}  // namespace ccv2
