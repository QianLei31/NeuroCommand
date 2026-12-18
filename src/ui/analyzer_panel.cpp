#include "ui/analyzer_panel.h"
#include "ui/array_spectrum_panel.h"
#include "signal/spectrum_units.h"
#include <QTabBar>

#include <QComboBox>
#include <QFrame>
#include <QColor>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLayoutItem>
#include <QMetaObject>
#include <QPointer>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSplitter>
#include <QStyle>
#include <QStackedWidget>
#include <QTabWidget>
#include <QToolButton>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>
#include <QtConcurrent>
#include <stdexcept>

#include "core/constants.h"
#include "core/channel_routing.h"
#include "core/observation_group.h"
#include "ui/observation_controls.h"
#include "ui/channel_presentation.h"
#include "core/tdm_context.h"
#include "service/session_hub.h"
#include "signal/sndr_calculator.h"
#include "ui/waveform_widget.h"

namespace ccv2 {

namespace {

constexpr int kMaxPlottedChannels = 2;
constexpr int kAllChannelCount = 256;
constexpr double kAllChannelRefreshHz = 0.5;
constexpr int kAllChannelWavePoints = 1024;
constexpr int kAllChannelRenderPoints = 512;
constexpr int kAnalysisRenderPoints = 8192;

struct FftStats {
    double fin{0.0};
    double sndr{0.0};
    double enob{0.0};
    double snr{0.0};
    double sfdr{0.0};
    double thd{0.0};
    double thdOdd{0.0};
    double thdEven{0.0};
    double irnPower{0.0};
    double irn{0.0};
    double fom{0.0};
};

struct FftStatsRow {
    const char *name;
    const char *key;
    const char *unit;
    const char *bestMode;
};

constexpr FftStatsRow kStatsRows[] = {
    {"Fin", "fin", "Hz", "none"},
    {"SNDR", "sndr", "dB", "max"},
    {"ENOB", "enob", "bit", "max"},
    {"SNR", "snr", "dB", "max"},
    {"SFDR", "sfdr", "dB", "max"},
    {"THD", "thd", "dB", "max"},
    {"THD_odd", "thdOdd", "dB", "max"},
    {"THD_even", "thdEven", "dB", "max"},
    {"IRN_Power", "irnPower", "dB", "min"},
    {"IRN", "irn", "µVrms", "min"},
    {"FoM", "fom", "dB", "max"},
};

struct FftInput {
    QVector<double> data;
    ObservationChannel channel;
    QColor color;
    Qt::PenStyle style{Qt::SolidLine};
};

struct ChannelMomentStats {
    double mean{0.0};
    double rms{0.0};
    double p2p{0.0};
    double minV{0.0};
    double maxV{0.0};
    int samples{0};
};

struct MultiChannelStats {
    int outputs{0};
    int samplesMin{0};
    int samplesMax{0};
    double meanAvg{0.0};
    double rmsAvg{0.0};
    double rmsMax{0.0};
    double p2pAvg{0.0};
    double p2pMax{0.0};
    double minV{0.0};
    double maxV{0.0};
};

struct TdmSeries {
    QVector<double> data;
    qint64 first=0;
    int localEle{-1};
};

int floorPowerOfTwo(int value) {
    int p = 1;
    while (p <= value / 2) {
        p *= 2;
    }
    return qMax(256, p);
}



QString formatStatValue(const QString &key, double value) {
    if (!std::isfinite(value)) {
        return QStringLiteral("-");
    }

    int decimals = 2;
    if (key == QStringLiteral("irn")) {
        decimals = 3;
    } else if (key == QStringLiteral("fin")) {
        decimals = 2;
    }

    return QString::number(value,'f',decimals);
}

ChannelMomentStats calculateMomentStats(const QVector<double> &data)
{
    ChannelMomentStats stats;
    stats.samples = data.size();
    if (data.isEmpty()) {
        return stats;
    }

    double sum = 0.0;
    double sumSq = 0.0;
    double minV = data.first();
    double maxV = data.first();
    for (double v : data) {
        sum += v;
        sumSq += v * v;
        minV = qMin(minV, v);
        maxV = qMax(maxV, v);
    }
    const double invN = 1.0 / static_cast<double>(data.size());
    stats.mean = sum * invN;
    const double variance = qMax(0.0, sumSq * invN - stats.mean * stats.mean);
    stats.rms = std::sqrt(variance);
    stats.p2p = maxV - minV;
    stats.minV = minV;
    stats.maxV = maxV;
    return stats;
}

MultiChannelStats summarizeMultiChannelStats(const QVector<WaveformWidget::PlotSeries> &series)
{
    MultiChannelStats summary;
    summary.minV = std::numeric_limits<double>::infinity();
    summary.maxV = -std::numeric_limits<double>::infinity();
    summary.samplesMin = std::numeric_limits<int>::max();

    for (const auto &s : series) {
        const ChannelMomentStats st = calculateMomentStats(s.data);
        if (st.samples <= 0) {
            continue;
        }
        ++summary.outputs;
        summary.samplesMin = qMin(summary.samplesMin, st.samples);
        summary.samplesMax = qMax(summary.samplesMax, st.samples);
        summary.meanAvg += st.mean;
        summary.rmsAvg += st.rms;
        summary.rmsMax = qMax(summary.rmsMax, st.rms);
        summary.p2pAvg += st.p2p;
        summary.p2pMax = qMax(summary.p2pMax, st.p2p);
        summary.minV = qMin(summary.minV, st.minV);
        summary.maxV = qMax(summary.maxV, st.maxV);
    }

    if (summary.outputs > 0) {
        const double invOutputs = 1.0 / static_cast<double>(summary.outputs);
        summary.meanAvg *= invOutputs;
        summary.rmsAvg *= invOutputs;
        summary.p2pAvg *= invOutputs;
    } else {
        summary.samplesMin = 0;
        summary.minV = 0.0;
        summary.maxV = 0.0;
    }
    return summary;
}

double statValue(const FftStats &stats, const QString &key) {
    if (key == QStringLiteral("fin")) return stats.fin;
    if (key == QStringLiteral("sndr")) return stats.sndr;
    if (key == QStringLiteral("enob")) return stats.enob;
    if (key == QStringLiteral("snr")) return stats.snr;
    if (key == QStringLiteral("sfdr")) return stats.sfdr;
    if (key == QStringLiteral("thd")) return stats.thd;
    if (key == QStringLiteral("thdOdd")) return stats.thdOdd;
    if (key == QStringLiteral("thdEven")) return stats.thdEven;
    if (key == QStringLiteral("irnPower")) return stats.irnPower;
    if (key == QStringLiteral("irn")) return stats.irn;
    if (key == QStringLiteral("fom")) return stats.fom;
    return 0.0;
}

QVector<double> convertAdcValues(const QVector<qint32> &raw) {
    QVector<double> out;
    out.reserve(raw.size());
    for (qint32 v : raw) {
        out.push_back(v*kAdcVoltsPerCode);
    }
    return out;
}

QVector<TdmSeries> splitTdmSeries(qint64 first,
                                  const QVector<qint32> &raw,
                                  const QVector<int> &relativeSlots)
{
    QVector<TdmSeries> result;
    const auto n=raw.size();
    for(int slot:relativeSlots){
        TdmSeries part;part.localEle=slot;
        part.data.reserve(n/kTdmPhaseCount+1);
        const int offset=(slot-tdmPhaseForFrame(first)+kTdmPhaseCount)%kTdmPhaseCount;
        part.first=first+offset;
        for(qsizetype i=offset;i<n;i+=kTdmPhaseCount)part.data.push_back(raw[i]*kAdcVoltsPerCode);
        result.append(std::move(part));
    }
    return result;
}

}  // namespace

class FftStatsTable : public QWidget {
public:
    explicit FftStatsTable(QWidget *parent = nullptr) : QWidget(parent) {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0,8,0,0);
        layout->setSpacing(6);
        m_sourceLabel=new QLabel;
        m_sourceLabel->setObjectName("analyzerStatsSource");
        m_sourceLabel->setWordWrap(true);
        layout->addWidget(m_sourceLabel);
        m_table=new QTableWidget(static_cast<int>(std::size(kStatsRows)),3,this);
        m_table->setObjectName("analyzerFftStats");
        m_table->setHorizontalHeaderLabels({QStringLiteral("指标"),QStringLiteral("当前"),QStringLiteral("最好")});
        m_table->verticalHeader()->hide();
        m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        m_table->setSelectionMode(QAbstractItemView::NoSelection);
        m_table->setFocusPolicy(Qt::NoFocus);
        m_table->setShowGrid(false);m_table->setAlternatingRowColors(true);
        m_table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        m_table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::ResizeToContents);
        m_table->verticalHeader()->setDefaultSectionSize(23);
        m_table->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
        m_table->setMaximumHeight(23*m_table->rowCount()+42);
        m_table->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);

        for (int row = 0; row < m_table->rowCount(); ++row) {
            const auto &metric=kStatsRows[row];
            auto *name=new QTableWidgetItem(QStringLiteral("%1 · %2").arg(QString::fromLatin1(metric.name),QString::fromUtf8(metric.unit)));
            name->setTextAlignment(Qt::AlignLeft|Qt::AlignVCenter);
            m_table->setItem(row, 0, name);
            auto *current = new QTableWidgetItem(QStringLiteral("-"));
            current->setTextAlignment(Qt::AlignRight|Qt::AlignVCenter);
            m_table->setItem(row, 1, current);
            auto *best = new QTableWidgetItem(QStringLiteral("-"));
            best->setTextAlignment(Qt::AlignRight|Qt::AlignVCenter);
            m_table->setItem(row, 2, best);
        }
        layout->addWidget(m_table);

        auto *resetButton = new QPushButton(QStringLiteral("重置最优值"), this);
        resetButton->setProperty("variant", "secondary");
        resetButton->setToolTip(QStringLiteral("清空历史最好值，保留当前读数"));
        connect(resetButton,&QPushButton::clicked,this,[this](){resetBest(false);});
        layout->addWidget(resetButton,0,Qt::AlignLeft);layout->addStretch();

        resetBest();
    }

    void resetBest(bool clearCurrent=true) {
        if(clearCurrent){m_analysisError.clear();m_analysisDetail.clear();}
        m_best.clear();
        for (const FftStatsRow &row : kStatsRows) {
            const QString key = QString::fromLatin1(row.key);
            const QString mode = QString::fromLatin1(row.bestMode);
            if (mode == QStringLiteral("max")) {
                m_best.insert(key, -std::numeric_limits<double>::infinity());
            } else if (mode == QStringLiteral("min")) {
                m_best.insert(key, std::numeric_limits<double>::infinity());
            } else {
                m_best.insert(key, std::numeric_limits<double>::quiet_NaN());
            }
        }
        for (int row = 0; row < m_table->rowCount(); ++row) {
            if(clearCurrent){m_table->item(row,1)->setText("-");m_table->item(row,1)->setToolTip({});}
            m_table->item(row,2)->setText("-");m_table->item(row,2)->setToolTip({});
        }
        setSourceLabel(m_source);
    }

    void updateStats(const FftStats &stats) {
        m_analysisError.clear();m_analysisDetail.clear();
        setSourceLabel(m_source);
        for (int row = 0; row < m_table->rowCount(); ++row) {
            const QString key = QString::fromLatin1(kStatsRows[row].key);
            const QString mode = QString::fromLatin1(kStatsRows[row].bestMode);
            const double value = statValue(stats, key);
            setReading(row,1,formatStatValue(key,value));

            if (mode == QStringLiteral("max")) {
                if (value > m_best.value(key)) {
                    m_best.insert(key, value);
                }
            } else if (mode == QStringLiteral("min")) {
                if (value < m_best.value(key)) {
                    m_best.insert(key, value);
                }
            }
            setReading(row,2,formatStatValue(key,m_best.value(key)));
        }
    }

    void setSourceLabel(const QString &label) {
        m_source = label;
        m_sourceLabel->setText((label.isEmpty()?QStringLiteral("未选输出"):label)
            +(m_analysisError.isEmpty()?QString():QStringLiteral("\n")+m_analysisError));
        m_sourceLabel->setToolTip(m_analysisDetail.isEmpty()?m_analysisError:m_analysisDetail);
    }

    void invalidateCurrent(const QString &reason,const QString &detail={}) {
        m_analysisError=reason;m_analysisDetail=detail;
        for(int row=0;row<m_table->rowCount();++row)setReading(row,1,QStringLiteral("-"));
        setSourceLabel(m_source);
    }

private:
    void setReading(int row,int col,const QString &text){
        auto *item=m_table->item(row,col);
        if(item->text()!=text){item->setText(text);item->setToolTip(text);}
    }
    QString m_source;
    QString m_analysisError,m_analysisDetail;
    QTableWidget *m_table{nullptr};
    QLabel *m_sourceLabel{nullptr};
    QMap<QString, double> m_best;
};

class MultiChannelStatsTable : public QWidget {
public:
    explicit MultiChannelStatsTable(QWidget *parent = nullptr) : QWidget(parent) {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0,8,0,0);
        layout->setSpacing(6);
        auto *title=new QLabel(QStringLiteral("所有显示通道"),this);
        title->setObjectName("analyzerStatsSource");layout->addWidget(title);
        m_table=new QTableWidget(7,2,this);
        m_table->setObjectName("analyzerTimeStats");
        m_table->setHorizontalHeaderLabels({QStringLiteral("指标"),QStringLiteral("当前")});
        m_table->verticalHeader()->hide();
        m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        m_table->setSelectionMode(QAbstractItemView::NoSelection);
        m_table->setFocusPolicy(Qt::NoFocus);
        m_table->setShowGrid(false);m_table->setAlternatingRowColors(true);
        m_table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        m_table->verticalHeader()->setDefaultSectionSize(23);
        m_table->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
        m_table->setMaximumHeight(23*m_table->rowCount()+42);
        m_table->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);
        const QStringList names={
            QStringLiteral("显示路数"),QStringLiteral("每路点数"),QStringLiteral("平均直流"),
            QStringLiteral("平均 AC RMS"),QStringLiteral("最大 AC RMS"),
            QStringLiteral("平均峰峰值"),QStringLiteral("最大峰峰值"),
        };
        for (int row = 0; row < names.size(); ++row) {
            auto *name = new QTableWidgetItem(names[row]);
            name->setTextAlignment(Qt::AlignLeft|Qt::AlignVCenter);
            m_table->setItem(row, 0, name);
            auto *value = new QTableWidgetItem(QStringLiteral("-"));
            value->setTextAlignment(Qt::AlignRight|Qt::AlignVCenter);
            m_table->setItem(row, 1, value);
        }
        layout->addWidget(m_table);layout->addStretch();
    }

    void updateStats(const MultiChannelStats &stats) {
        if (stats.outputs <= 0) {
            reset();
            return;
        }
        m_table->item(0, 1)->setText(QString::number(stats.outputs));
        m_table->item(1,1)->setText(stats.samplesMin==stats.samplesMax?QString::number(stats.samplesMin):QStringLiteral("%1–%2").arg(stats.samplesMin).arg(stats.samplesMax));
        m_table->item(2, 1)->setText(voltageText(stats.meanAvg));
        m_table->item(3, 1)->setText(voltageText(stats.rmsAvg));
        m_table->item(4, 1)->setText(voltageText(stats.rmsMax));
        m_table->item(5, 1)->setText(voltageText(stats.p2pAvg));
        m_table->item(6, 1)->setText(voltageText(stats.p2pMax));
    }

    void reset() {
        for (int row = 0; row < m_table->rowCount(); ++row) {
            m_table->item(row, 1)->setText(QStringLiteral("-"));
        }
    }

private:
    QTableWidget *m_table{nullptr};
};

AnalyzerPanel::AnalyzerPanel(ConfigManager *cfgMgr,
                             NetworkState *networkState,
                             ChannelAddressState *channelState,
                             QWidget *parent)
    : QWidget(parent),
      m_cfgMgr(cfgMgr),
      m_channelState(channelState),
      m_rawQueue(std::make_shared<ThreadSafeQueue<QByteArray>>(200)),
      m_stopFlag(std::make_unique<std::atomic_bool>(false)) {
    Q_UNUSED(networkState);
    m_saveDebounceTimer.setSingleShot(true);
    m_saveDebounceTimer.setInterval(500);
    connect(&m_saveDebounceTimer, &QTimer::timeout, this, &AnalyzerPanel::saveAnalyzerConfigNow);

    ConfigMap parser = cfgMgr->load();
    m_cfg.samplingRate = parser.value(QStringLiteral("Signal")).value(QStringLiteral("sampling_rate"), QStringLiteral("20000")).toDouble();
    m_cfg.refreshHz = parser.value(QStringLiteral("Signal")).value(QStringLiteral("refresh_hz"), QStringLiteral("10")).toDouble();
    m_cfg.wavePoints = parser.value(QStringLiteral("Signal")).value(QStringLiteral("wave_points"), QStringLiteral("8000")).toInt();
    m_cfg.fftEnabled = parser.value(QStringLiteral("Signal")).value(QStringLiteral("fft_enabled"), QStringLiteral("1")).toInt() != 0;
    m_cfg.fftPoints = parser.value(QStringLiteral("Signal")).value(QStringLiteral("fft_points"), QStringLiteral("2048")).toInt();
    m_cfg.fftWindow = parser.value(QStringLiteral("Signal")).value(QStringLiteral("fft_window"), QStringLiteral("hann"));
    m_cfg.fftDcBins = parser.value(QStringLiteral("Signal")).value(QStringLiteral("fft_dc_bins"), QStringLiteral("5")).toInt();
    m_cfg.fftSigBins = parser.value(QStringLiteral("Signal")).value(QStringLiteral("fft_sig_bins"), QStringLiteral("5")).toInt();
    m_cfg.fftBandwidthHz = parser.value(QStringLiteral("Signal"))
                                .value(QStringLiteral("fft_bandwidth_hz"),
                                       QString::number(m_cfg.samplingRate / 2.0))
                                .toDouble();
    if (m_cfg.fftBandwidthHz <= 0.0) {
        m_cfg.fftBandwidthHz = m_cfg.samplingRate / 2.0;
    }
    m_cfg.irnGain = parser.value(QStringLiteral("Signal")).value(QStringLiteral("irn_gain"), QStringLiteral("60")).toDouble();
    if (m_cfg.irnGain <= 0.0) {
        m_cfg.irnGain = 60.0;
    }
    m_cfg.fftYMode = parser.value(QStringLiteral("Signal"))
                         .value(QStringLiteral("fft_y_mode"), QStringLiteral("dbfs"))
                         .trimmed()
                         .toLower();
    m_cfg.inputReference=parser.value("Signal").value("fft_input_reference",m_cfg.fftYMode=="density"?"1":"0").toInt()!=0;
    m_cfg.logNoiseAxis=parser.value("Signal").value("fft_log_noise_axis","1").toInt()!=0;
    m_cfg.fftYMode=spectrumKey(spectrumUnit(m_cfg.fftYMode));
    m_cfg.channels = parser.value(QStringLiteral("Analyzer")).value(QStringLiteral("channels"), QStringLiteral("239,240"));
    if (m_cfg.channels.trimmed() == QStringLiteral("0-255")) {
        m_cfg.channels = QStringLiteral("239,240");
        m_cfg.refreshHz = qMax(10.0, m_cfg.refreshHz);
        m_cfg.wavePoints = qMax(8000, m_cfg.wavePoints);
        m_cfg.fftEnabled = true;
        parser[QStringLiteral("Analyzer")][QStringLiteral("channels")] = m_cfg.channels;
        parser[QStringLiteral("Signal")][QStringLiteral("refresh_hz")] =
            QString::number(m_cfg.refreshHz, 'g', 12);
        parser[QStringLiteral("Signal")][QStringLiteral("wave_points")] =
            QString::number(m_cfg.wavePoints);
        parser[QStringLiteral("Signal")][QStringLiteral("fft_enabled")] =
            QStringLiteral("1");
        cfgMgr->save(parser);
    }
    // TDM state is global ([Session] via SessionHub's TdmContext); the
    // controls are synced from it in setSessionHub.
    m_cfg.statsSource=parser.value("Analyzer").value("stats_source");
    if(m_cfg.statsSource.startsWith("CH"))m_cfg.statsSource.replace(0,2,QStringLiteral("ADC "));
    m_cfg.statsSource.replace(QStringLiteral("相对槽 "),QStringLiteral("R"));
    m_cfg.channelSource=qBound(int(SharedGroup),parser.value("Analyzer").value("channel_source","0").toInt(),int(FocusedChannel));
    setObjectName("analyzerWorkspace");

    auto *outer=new QVBoxLayout(this);
    outer->setContentsMargins(14,10,14,7);outer->setSpacing(5);
    auto *stack=new QStackedWidget;
    auto *conventional=new QWidget;
    auto *main=new QVBoxLayout(conventional);
    main->setContentsMargins(0,0,0,0);
    main->setSpacing(7);
    auto *heading=new QHBoxLayout;
    auto *title=new QLabel(QStringLiteral("信号分析"));
    title->setObjectName("monitorTitle");
    heading->addWidget(title);
    auto *views=new QTabBar;views->setObjectName("analyzerViews");
    views->setDrawBase(false);views->addTab(QStringLiteral("通道分析"));views->addTab(QStringLiteral("全通道频谱"));
    heading->addWidget(views);heading->addStretch();

    auto makeToggle=[&heading](const QString &text,const QString &tip,const QIcon &icon){
        auto *button=new QToolButton;
        button->setObjectName("analyzerDrawerButton");
        button->setText(text);button->setToolTip(tip);button->setIcon(icon);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        button->setCheckable(true);heading->addWidget(button);
        return button;
    };
    auto *resultsButton=makeToggle(QStringLiteral("指标"),QStringLiteral("显示或收起分析指标"),
                                   style()->standardIcon(QStyle::SP_FileDialogListView));
    auto *parametersButton=makeToggle(QStringLiteral("分析参数"),QStringLiteral("显示或收起分析参数"),
                                      style()->standardIcon(QStyle::SP_FileDialogDetailedView));
    outer->addLayout(heading);
    m_arraySpectrum=new ArraySpectrumPanel;
    stack->addWidget(conventional);stack->addWidget(m_arraySpectrum);
    outer->addWidget(stack,1);

    auto *pickRow=new QHBoxLayout;
    pickRow->setSpacing(7);
    auto label=[](const QString &name){
        auto *w=new QLabel(name);w->setProperty("role","field-label");return w;
    };
    pickRow->addWidget(label(QStringLiteral("通道")));
    m_observationSource=observationSource(this);
    m_observationSource->setProperty("role","analyzer-picker");
    m_observationSource->addItem(QStringLiteral("跟随焦点"));
    m_observationSource->setToolTip(QStringLiteral("共享组最多 2 个 ADC。跟随焦点只分析总览中选中的 ADC 或相对槽。"));
    m_observationSource->setCurrentIndex(m_cfg.channelSource);
    m_observationSource->setEnabled(false);
    pickRow->addWidget(m_observationSource);

    m_localEditor=new QWidget;
    auto *editLayout=new QHBoxLayout(m_localEditor);
    editLayout->setContentsMargins(0,0,0,0);editLayout->setSpacing(5);
    m_channelsEdit=new QLineEdit(m_cfg.channels);
    m_channelsEdit->setProperty("role","analyzer-picker");
    m_channelsEdit->setAccessibleName(QStringLiteral("本页 ADC 编号"));
    m_channelsEdit->setToolTip(QStringLiteral("最多 2 个 ADC，输入 0–255，例如 17,21；按回车应用"));
    m_channelsEdit->setFixedWidth(88);
    m_applyChannels=new QPushButton(QStringLiteral("应用"));
    m_applyChannels->setProperty("variant","secondary");
    m_applyChannels->setObjectName("analyzerApply");
    editLayout->addWidget(m_channelsEdit);editLayout->addWidget(m_applyChannels);
    pickRow->addWidget(m_localEditor);
    m_selectionSummary=new QLabel;
    m_selectionSummary->setProperty("role","caption");
    m_selectionSummary->setMinimumWidth(54);
    m_selectionSummary->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    pickRow->addWidget(m_selectionSummary,1);
    pickRow->addWidget(label(QStringLiteral("指标来源")));
    m_statsSourceCombo=new QComboBox;
    m_statsSourceCombo->setProperty("role","analyzer-picker");
    m_statsSourceCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_statsSourceCombo->setMinimumContentsLength(13);
    m_statsSourceCombo->setAccessibleName(QStringLiteral("频谱指标来源"));
    m_statsSourceCombo->setToolTip(QStringLiteral("选择频谱指标使用的通道；两张图仍显示所有已选曲线"));
    pickRow->addWidget(m_statsSourceCombo);
    main->addLayout(pickRow);

    m_analysisContext=new QLabel;
    m_analysisContext->setProperty("role","caption");m_analysisContext->setWordWrap(true);
    main->addWidget(m_analysisContext);
    m_legendLayout=new QHBoxLayout;
    m_legendLayout->setSpacing(14);m_legendLayout->addStretch();
    main->addLayout(m_legendLayout);

    m_statusLabel=new QLabel;
    m_statusLabel->setObjectName("analyzerNotice");m_statusLabel->setProperty("role","status-line");
    m_statusLabel->setWordWrap(true);m_statusLabel->hide();main->addWidget(m_statusLabel);

    auto *body=new QHBoxLayout;
    body->setSpacing(12);

    auto *drawer=new QStackedWidget;
    drawer->setObjectName("analyzerDrawer");drawer->setFixedWidth(248);
    auto *control=new QScrollArea;
    control->setObjectName("analyzerControlPanel");control->setWidgetResizable(true);
    control->setFrameShape(QFrame::NoFrame);control->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *controlBody=new QWidget;controlBody->setProperty("role","page-control-panel");
    auto *controlLayout=new QVBoxLayout(controlBody);
    controlLayout->setContentsMargins(0,0,2,0);controlLayout->setSpacing(8);
    control->setWidget(controlBody);
    auto *acqForm=addPlotSection(controlLayout,QStringLiteral("采样与显示"));
    auto *fftForm=addPlotSection(controlLayout,QStringLiteral("频谱参数"));
    auto *tools=addPlotSection(controlLayout,QStringLiteral("通道工具"));

    m_btnGetAddrAnalyzer=new QPushButton(QStringLiteral("载入接线图选区"));
    m_btnGetAddrAnalyzer->setToolTip(QStringLiteral("只读取通道图选区，不发送硬件命令；最多载入 2 个 ADC"));
    m_btnAllChannelsOverview=new QPushButton(QStringLiteral("256 路波形预览"));
    m_btnAllChannelsOverview->setCheckable(true);
    m_btnAllChannelsOverview->setToolTip(QStringLiteral("预览全部 ADC 原始波形；不分 TDM 槽，不做 FFT"));
    tools->addRow(m_btnGetAddrAnalyzer);tools->addRow(m_btnAllChannelsOverview);
    m_tdmCheckbox=new QCheckBox(QStringLiteral("TDM 分组"));
    m_tdmCheckbox->setToolTip(QStringLiteral("全局 TDM 状态，与通道总览及实时波形同步"));
    m_tdmPhaseCombo=new QComboBox;
    m_tdmPhaseCombo->addItem(QStringLiteral("R0 / R2"),0);
    m_tdmPhaseCombo->addItem(QStringLiteral("R1 / R3"),1);
    m_tdmPhaseCombo->setEnabled(false);
    m_refreshSpin = new QDoubleSpinBox;
    m_refreshSpin->setRange(kAllChannelRefreshHz, 60.0);
    m_refreshSpin->setDecimals(1);
    m_refreshSpin->setSingleStep(0.5);
    m_refreshSpin->setSuffix(QStringLiteral(" Hz"));
    m_refreshSpin->setValue(qMax(kAllChannelRefreshHz, m_cfg.refreshHz));
    m_fsSpin = new QDoubleSpinBox;
    m_fsSpin->setRange(1000.0, 1000000.0);
    m_fsSpin->setDecimals(2);
    m_fsSpin->setSuffix(QStringLiteral(" Hz"));
    m_fsSpin->setToolTip(QStringLiteral("未连接时设置下次实时接收的源采样率；采集或回放期间由数据源提供"));
    m_fsSpin->setValue(m_cfg.samplingRate);
    m_cfg.samplingRate = m_fsSpin->value();
    m_wavePointsSpin = new QSpinBox;
    m_wavePointsSpin->setRange(256, 262144);
    m_wavePointsSpin->setSingleStep(256);
    m_wavePointsSpin->setValue(qMax(256, m_cfg.wavePoints));
    m_fftEnabledCheckbox = new QCheckBox(QStringLiteral("计算并显示频谱"));
    m_fftEnabledCheckbox->setChecked(m_cfg.fftEnabled);
    m_fftPointsCombo = new QComboBox;
    for (int points = 256; points <= 262144; points *= 2) {
        m_fftPointsCombo->addItem(QString::number(points), points);
    }
    const int configuredFftPoints = floorPowerOfTwo(qMax(256, m_cfg.fftPoints));
    const int fftPointIndex = m_fftPointsCombo->findData(configuredFftPoints);
    m_fftPointsCombo->setCurrentIndex(qMax(0, fftPointIndex));
    m_fftWindowCombo = new QComboBox;
    m_fftWindowCombo->addItem(QStringLiteral("Rect"), QStringLiteral("rect"));
    m_fftWindowCombo->addItem(QStringLiteral("Hann"), QStringLiteral("hann"));
    m_fftWindowCombo->addItem(QStringLiteral("Blackman"), QStringLiteral("blackman"));
    m_fftWindowCombo->addItem(QStringLiteral("Blackman-Harris"), QStringLiteral("blackmanharris"));
    m_fftWindowCombo->addItem(QStringLiteral("Kaiser"), QStringLiteral("kaiser"));
    const int windowIndex = m_fftWindowCombo->findData(m_cfg.fftWindow.trimmed().toLower());
    m_fftWindowCombo->setCurrentIndex(windowIndex >= 0 ? windowIndex : 1);
    m_fftDcBinsSpin = new QSpinBox;
    m_fftDcBinsSpin->setRange(0, 2048);
    m_fftDcBinsSpin->setValue(qMax(0, m_cfg.fftDcBins));
    m_fftSigBinsSpin = new QSpinBox;
    m_fftSigBinsSpin->setRange(1, 2048);
    m_fftSigBinsSpin->setValue(qMax(1, m_cfg.fftSigBins));
    m_fftBandwidthSpin = new QDoubleSpinBox;
    m_fftBandwidthSpin->setRange(1.0, 10'000'000.0);
    m_fftBandwidthSpin->setDecimals(1);
    m_fftBandwidthSpin->setSingleStep(1000.0);
    m_fftBandwidthSpin->setSuffix(QStringLiteral(" Hz"));
    m_fftBandwidthSpin->setToolTip(QStringLiteral("SNDR/SNR/IRN 统计带宽；默认 fs/2，可手动改小"));
    m_fftBandwidthSpin->setValue(qMax(1.0, m_cfg.fftBandwidthHz));
    m_irnGainSpin = new QDoubleSpinBox;
    m_irnGainSpin->setRange(0.001, 1'000'000.0);
    m_irnGainSpin->setDecimals(3);
    m_irnGainSpin->setSingleStep(1.0);
    m_irnGainSpin->setSuffix(QStringLiteral(" x"));
    m_irnGainSpin->setToolTip(QStringLiteral("等效输入噪声 = 输出积分噪声 / Gain * 1e6 (uVrms)"));
    m_irnGainSpin->setValue(qMax(0.001, m_cfg.irnGain));
    m_fftYModeCombo = new QComboBox;
    for(auto u:{SpectrumUnit::Dbfs,SpectrumUnit::DbvDensity,SpectrumUnit::NvDensity})
        m_fftYModeCombo->addItem(unitSymbol(u),spectrumKey(u));
    m_fftYModeCombo->setCurrentIndex(m_fftYModeCombo->findData(m_cfg.fftYMode));
    m_fftYModeCombo->setToolTip(QStringLiteral("dBFS 是相对于 1.8 Vpp 正弦的幅度谱；后两项是单边电压噪声密度。"));
    m_referenceSide=new QComboBox;m_referenceSide->addItems({QStringLiteral("ADC 侧"),QStringLiteral("输入等效")});
    m_referenceSide->setCurrentIndex(m_cfg.inputReference?1:0);
    m_noiseAxis=new QComboBox;m_noiseAxis->addItems({QStringLiteral("对数刻度"),QStringLiteral("线性刻度")});
    m_noiseAxis->setCurrentIndex(m_cfg.logNoiseAxis?0:1);
    acqForm->addRow(QStringLiteral("源采样率"),m_fsSpin);
    acqForm->addRow(QStringLiteral("时域点数"),m_wavePointsSpin);
    acqForm->addRow(QStringLiteral("刷新率"),m_refreshSpin);
    acqForm->addRow(m_tdmCheckbox);
    acqForm->addRow(QStringLiteral("相对槽"),m_tdmPhaseCombo);
    fftForm->addRow(m_fftEnabledCheckbox);
    fftForm->addRow(QStringLiteral("FFT 点数"),m_fftPointsCombo);
    fftForm->addRow(QStringLiteral("窗函数"),m_fftWindowCombo);
    fftForm->addRow(QStringLiteral("DC 排除点"),m_fftDcBinsSpin);
    fftForm->addRow(QStringLiteral("基波 ± 点"),m_fftSigBinsSpin);
    fftForm->addRow(QStringLiteral("统计带宽"),m_fftBandwidthSpin);
    fftForm->addRow(QStringLiteral("输入增益"),m_irnGainSpin);
    fftForm->addRow(QStringLiteral("纵轴"),m_fftYModeCombo);
    fftForm->addRow(QStringLiteral("参考端"),m_referenceSide);
    fftForm->addRow(QStringLiteral("密度刻度"),m_noiseAxis);
    controlLayout->addStretch();

    auto *plots=new QSplitter(Qt::Vertical);
    plots->setObjectName("analyzerPlots");plots->setChildrenCollapsible(false);
    plots->setHandleWidth(6);
    auto chart=[plots](const QString &title,WaveformWidget *plot){
        auto *section=new QWidget;
        auto *layout=new QVBoxLayout(section);
        layout->setContentsMargins(0,0,0,0);layout->setSpacing(3);
        auto *bar=new QHBoxLayout;
        auto *caption=new QLabel(title);caption->setObjectName("analyzerChartTitle");
        auto *reset=plotButton(PlotTool::ResetZoom);
        compactPlotButton(reset);reset->setToolTip(QStringLiteral("复位%1缩放").arg(title));
        reset->setAccessibleName(reset->toolTip());
        QObject::connect(reset,&QPushButton::clicked,plot,&WaveformWidget::resetViewZoom);
        bar->addWidget(caption);bar->addStretch();bar->addWidget(reset);
        layout->addLayout(bar);layout->addWidget(plot,1);
        plots->addWidget(section);
        return section;
    };
    m_wavePlot=new WaveformWidget;
    m_wavePlot->setObjectName("analyzerWavePlot");
    m_wavePlot->setYRange(0.0,1.8);
    m_wavePlot->setAxisLabels(QStringLiteral("时间 (s)"),QStringLiteral("ADC 电压 (V)"));
    m_wavePlot->setMaxRenderPoints(kAnalysisRenderPoints);m_wavePlot->setDenseGrid(false);
    m_wavePlot->setLegendVisible(false);m_wavePlot->setMinimumHeight(148);
    chart(QStringLiteral("时域波形"),m_wavePlot);
    m_fftPlot=new WaveformWidget;
    m_fftPlot->setObjectName("analyzerSpectrumPlot");
    m_fftPlot->setLogXScale(true);m_fftPlot->setMaxRenderPoints(kAnalysisRenderPoints);m_fftPlot->setDenseGrid(false);
    m_fftPlot->setLegendVisible(false);m_fftPlot->setMinimumHeight(148);
    applyFftYAxisMode();
    m_fftSection=chart(QStringLiteral("频谱"),m_fftPlot);
    plots->setStretchFactor(0,1);plots->setStretchFactor(1,1);
    plots->setSizes({320,360});
    body->addWidget(plots,1);

    m_resultsTabs=new QTabWidget;
    m_resultsTabs->setObjectName("analyzerResults");
    m_resultsTabs->setDocumentMode(true);
    m_fftStats=new FftStatsTable;
    m_timeStats=new MultiChannelStatsTable;
    m_resultsTabs->addTab(m_fftStats,QStringLiteral("频谱指标"));
    m_resultsTabs->addTab(m_timeStats,QStringLiteral("时域统计"));
    drawer->addWidget(m_resultsTabs);drawer->addWidget(control);
    body->addWidget(drawer);
    main->addLayout(body,1);

    auto syncDrawer=[=](QToolButton *chosen,QToolButton *other,int index,bool open){
        if(open){
            const QSignalBlocker blocker(other);
            other->setChecked(false);drawer->setCurrentIndex(index);
        }
        drawer->setVisible(open || other->isChecked());
    };
    connect(resultsButton,&QToolButton::toggled,this,[=](bool open){syncDrawer(resultsButton,parametersButton,0,open);});
    connect(parametersButton,&QToolButton::toggled,this,[=](bool open){syncDrawer(parametersButton,resultsButton,1,open);});
    resultsButton->setChecked(true);

    auto *footer=new QHBoxLayout;
    m_sourceStatus=new QLabel;m_sourceStatus->setObjectName("monitorSource");
    m_lossStatus=new QLabel;m_lossStatus->setObjectName("monitorLoss");m_lossStatus->setWordWrap(true);
    m_lossStatus->setAlignment(Qt::AlignRight|Qt::AlignVCenter);
    footer->addWidget(m_sourceStatus);footer->addWidget(m_lossStatus,1);main->addLayout(footer);

    connect(&m_timer, &QTimer::timeout, this, &AnalyzerPanel::updatePlots);
    connect(m_btnGetAddrAnalyzer, &QPushButton::clicked, this, &AnalyzerPanel::onGetChannelAddress);
    connect(m_btnAllChannelsOverview, &QPushButton::toggled, this, &AnalyzerPanel::setAllChannelsOverviewMode);
    connect(m_observationSource,&QComboBox::currentIndexChanged,this,[this](int index){
        m_cfg.channelSource=index;
        scheduleSaveAnalyzerConfig();
        applyChannelSelection();
    });
    connect(m_applyChannels,&QPushButton::clicked,this,&AnalyzerPanel::applyLocalChannels);
    connect(m_channelsEdit,&QLineEdit::returnPressed,this,&AnalyzerPanel::applyLocalChannels);
    connect(m_channelsEdit,&QLineEdit::textChanged,this,[this](){updateWorkspace();});
    connect(m_refreshSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double) {
        scheduleSaveAnalyzerConfig();
        if (m_timer.isActive()) {
            startTimer();
        }
    });
    connect(m_statsSourceCombo,&QComboBox::currentIndexChanged,this,[this](){
        m_cfg.statsSource=m_statsSourceCombo->currentText();
        resetFftStats();
        scheduleSaveAnalyzerConfig();
        updatePlots();
    });
    // The widgets mirror the global TdmContext; applyGlobalTdmState (driven
    // by the context's changed signal) performs the actual page update, also
    // when the change came from another page or a replay restore. Overview
    // mode never reaches here: it flips the widgets under QSignalBlocker.
    connect(m_tdmCheckbox, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_hub && m_hub->tdmContext() && !m_allChannelsOverviewMode) {
            auto *context=m_hub->tdmContext();
            {
                const QSignalBlocker guard(m_tdmCheckbox);
                m_tdmCheckbox->setChecked(context->enabled());
            }
            context->requestMode(checked);
            return;
        }
        if (m_tdmPhaseCombo) {
            m_tdmPhaseCombo->setEnabled(checked);
        }
        applyChannelSelection();
    });
    connect(m_tdmPhaseCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        if (m_hub && m_hub->tdmContext() && !m_allChannelsOverviewMode) {
            m_hub->tdmContext()->setPair02(
                m_tdmPhaseCombo->currentData().toInt() == 0);
            return;
        }
        applyChannelSelection();
    });

    connect(m_fftEnabledCheckbox,&QCheckBox::toggled,this,[this](){
        syncFftUiState();
        resetFftStats();
        m_fftPlot->setSeries({});
        scheduleSaveAnalyzerConfig();
        updateWorkspace();
        updatePlots();
    });
    connect(m_fsSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double fs) {
        if (!m_hub || !m_hub->isRunning()) {
            m_cfg.samplingRate = fs;
            emit configuredLiveSampleRateChanged();
        }
        resetFftStats();
        syncSamplingControls();
        scheduleSaveAnalyzerConfig();
    });
    connect(m_wavePointsSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) {
        scheduleSaveAnalyzerConfig();
    });
    connect(m_wavePointsSpin, &QSpinBox::editingFinished, this, [this]() {
        restartPipelineIfRunning();
    });
    connect(m_fftPointsCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        resetFftStats();
        scheduleSaveAnalyzerConfig();
        restartPipelineIfRunning();
    });
    connect(m_fftWindowCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        resetFftStats();
        updateWorkspace();
        scheduleSaveAnalyzerConfig();
    });
    connect(m_fftDcBinsSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) {
        resetFftStats();
        scheduleSaveAnalyzerConfig();
    });
    connect(m_fftSigBinsSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) {
        resetFftStats();
        scheduleSaveAnalyzerConfig();
    });
    connect(m_fftBandwidthSpin,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this](double bw){
        m_cfg.fftBandwidthHz=bw;
        resetFftStats();
        scheduleSaveAnalyzerConfig();
    });
    connect(m_irnGainSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double) {
        resetFftStats(false);
        applyFftYAxisMode();
        scheduleSaveAnalyzerConfig();
    });
    auto changeScale=[this] {
        m_fftPlot->resetViewZoom();
        applyFftYAxisMode();
        syncFftUiState();
        scheduleSaveAnalyzerConfig();
    };
    connect(m_fftYModeCombo,&QComboBox::currentIndexChanged,this,changeScale);
    connect(m_referenceSide,&QComboBox::currentIndexChanged,this,changeScale);
    connect(m_noiseAxis,&QComboBox::currentIndexChanged,this,changeScale);
    m_arraySpectrum->bindScales(m_irnGainSpin,m_fftYModeCombo,m_referenceSide,m_noiseAxis);
    connect(views,&QTabBar::currentChanged,this,[this,stack,resultsButton,parametersButton](int i){
        m_arraySpectrumShown=i==1;
        if(m_arraySpectrumShown && m_isRunning)stopAll();
        stack->setCurrentIndex(i);
        resultsButton->setVisible(!m_arraySpectrumShown);parametersButton->setVisible(!m_arraySpectrumShown);
        if(!m_arraySpectrumShown && isVisible())onActivated();
    });
    syncFftUiState();
    applyChannelSelection();
    updateSourceStatus();
}

QPair<QVector<QVector<int>>, QVector<int>> AnalyzerPanel::parseChannelGroups(const QString &text) const {
    QVector<QVector<int>> groups;
    QVector<int> flat;
    const QString t = text.trimmed();
    if(t.isEmpty())throw std::runtime_error("请输入 ADC 编号");

    const QStringList groupTexts = t.split(';', Qt::SkipEmptyParts);
    QSet<int> seenGlobal;
    for (const QString &grp : groupTexts) {
        const QStringList items = grp.split(',', Qt::SkipEmptyParts);
        QVector<int> g;
        for (const QString &it : items) {
            const QString token = it.trimmed();
            if (token.isEmpty()) {
                continue;
            }

            QVector<int> parsed;
            if (token.contains('-')) {
                const QStringList ends = token.split('-', Qt::KeepEmptyParts);
                if (ends.size() != 2) {
                    throw std::runtime_error("通道范围格式不正确");
                }
                bool okA = false;
                bool okB = false;
                int a = ends[0].trimmed().toInt(&okA);
                int b = ends[1].trimmed().toInt(&okB);
                if (!okA || !okB) {
                    throw std::runtime_error("通道范围格式不正确");
                }
                if (a > b) {
                    std::swap(a, b);
                }
                if (a < 0 || b >= kChannelsTotal) {
                    throw std::runtime_error("ADC 编号须在 0–255");
                }
                parsed.reserve(b - a + 1);
                for (int ch = a; ch <= b; ++ch) {
                    parsed.push_back(ch);
                }
            } else {
                bool ok = false;
                const int ch = token.toInt(&ok);
                if (!ok || ch < 0 || ch >= kChannelsTotal) {
                    throw std::runtime_error("ADC 编号须在 0–255");
                }
                parsed.push_back(ch);
            }

            for (int ch : parsed) {
                if (seenGlobal.contains(ch)) {
                    throw std::runtime_error("ADC 编号不能重复");
                }
                seenGlobal.insert(ch);
                g.push_back(ch);
                flat.push_back(ch);
            }
        }
        if (!g.isEmpty()) {
            groups.push_back(g);
        }
    }

    if (groups.isEmpty()) {
        throw std::runtime_error("请输入有效 ADC 编号");
    }
    if (flat.size() > maxSelectableChannels()) {
        throw std::runtime_error(m_allChannelsOverviewMode
                                     ? "256通道概览最多选择256个通道"
                                     : "普通分析最多只能选择2个通道");
    }

    QVector<int> unique;
    QSet<int> seen;
    for (int ch : flat) {
        if (!seen.contains(ch)) {
            seen.insert(ch);
            unique.push_back(ch);
        }
    }
    return {groups, unique};
}

bool AnalyzerPanel::usingSharedGroup() const {
    return !m_allChannelsOverviewMode && m_observationGroup && m_observationSource->currentIndex()==SharedGroup
        && !m_observationGroup->channels().isEmpty();
}

bool AnalyzerPanel::followingFocus() const {
    return !m_allChannelsOverviewMode && m_observationGroup && m_observationSource->currentIndex()==FocusedChannel;
}

QVector<int> AnalyzerPanel::observationSlots(int adc,bool pair02) const {
    if(followingFocus()){
        const auto f=m_observationGroup->focusedChannel();
        return f.adc==adc && f.slot>=0 ? QVector<int>{f.slot} : QVector<int>{};
    }
    if(usingSharedGroup())return m_observationGroup->slotsFor(adc,pair02);
    const auto pair=tdmLocalElePair(pair02);
    return {pair.first,pair.second};
}

void AnalyzerPanel::setObservationGroup(ObservationGroup *group){
    m_observationGroup=group;
    m_observationSource->setEnabled(group!=nullptr);
    if(group){
        connect(group,&ObservationGroup::changed,this,[this](){
            if(!m_allChannelsOverviewMode && m_observationSource->currentIndex()==SharedGroup)applyChannelSelection();
        });
        connect(group,&ObservationGroup::focused,this,[this](int id,bool tdm){
            if(m_allChannelsOverviewMode)return;
            if(followingFocus()){
                applyChannelSelection();
            } else if(tdm==m_tdmCheckbox->isChecked()){
                const int i=m_statsSourceCombo->findText(channelDisplayName(sourceChannelForLane(id,tdm)));
                if(i>=0)m_statsSourceCombo->setCurrentIndex(i);
            }
        });
    }
    applyChannelSelection();
}

QPair<QVector<QVector<int>>, QVector<int>> AnalyzerPanel::getChannels() const {
    if(m_allChannelsOverviewMode)return parseChannelGroups(QStringLiteral("0-255"));
    const bool tdm=m_tdmCheckbox->isChecked();
    if(followingFocus()){
        const auto f=m_observationGroup->focusedChannel();
        if(!f.valid() || (f.slot>=0)!=tdm)throw std::runtime_error("当前模式未选焦点");
        return {{{f.adc}},{f.adc}};
    }
    if(usingSharedGroup()){
        auto ids=m_observationGroup->adcs(tdm);
        if(ids.isEmpty())throw std::runtime_error("共享组无当前模式通道");
        if(ids.size()>kMaxPlottedChannels)throw std::runtime_error("共享组超过 2 个 ADC，可切换「跟随焦点」或「本页自选」");
        return {{ids},ids};
    }
    return parseChannelGroups(m_cfg.channels);
}

void AnalyzerPanel::applyLocalChannels(){
    const QString input=m_channelsEdit->text().trimmed();
    try { parseChannelGroups(input); }
    catch(const std::exception &exc){
        showNotice(QStringLiteral("未应用 · %1").arg(QString::fromUtf8(exc.what())),"warn");
        return;
    }
    m_cfg.channels=input;
    m_cfg.channelSource=LocalChannels;
    {
        const QSignalBlocker blocker(m_observationSource);
        m_observationSource->setCurrentIndex(LocalChannels);
    }
    scheduleSaveAnalyzerConfig();
    applyChannelSelection();
}

void AnalyzerPanel::applyChannelSelection(bool rebuildBuffers){
    if(m_shuttingDown.load())return;
    updateWorkspace();
    QPair<QVector<QVector<int>>,QVector<int>> selection;
    try { selection=getChannels(); }
    catch(const std::exception &exc){
        if(m_isRunning)stopAll();
        m_groups.clear();m_channels.clear();
        clearAnalysis();
        showNotice(QString::fromUtf8(exc.what()),"warn");
        return;
    }
    const bool keep=m_isRunning && !rebuildBuffers && selection.second==m_channels;
    if(m_isRunning && !keep)stopAll();
    m_groups=selection.first;m_channels=selection.second;
    if(!keep && isVisible() && m_hub && m_hub->isRunning()){
        startLive();
        return;
    }
    if(!keep || configuredOutputLabels()!=m_legendLabels)clearAnalysis();
    showNotice({});
    if(keep)updatePlots();
}

void AnalyzerPanel::setupThreads(const QVector<int> &channels) {
    m_stopFlag = std::make_unique<std::atomic_bool>(false);
    m_rawQueue->clear();
    m_parsedFrames = 0;
    m_leftoverBytes = 0;
    m_lastBufferSamples = 0;

    m_processEnabledAtomic.store(true);

    qint64 initialFrameIndex = 0;
    if (m_hub) {
        initialFrameIndex = m_hub->addSubscriberWithFrameOrigin(m_rawQueue);
    }
    m_bufferCapacity=bufferCapacity();
    const quint64 epoch = m_hub ? m_hub->timelineEpoch() : 0;
    m_timelineEpoch.store(epoch);
    m_dataStore.reset(channels,m_bufferCapacity,initialFrameIndex,epoch);

    m_sorter = new SorterWorker(
        m_rawQueue,
        &m_dataStore,
        channels,
        nullptr,
        []() { return false; },
        [this]() { return m_processEnabledAtomic.load(); },
        m_stopFlag.get(),
        m_hub ? m_hub->timelineEpochCounter() : nullptr,
        this);
    SorterWorker *const activeSorter = m_sorter;
    m_firstRefreshPending = true;
    connect(m_sorter, &SorterWorker::framesParsed, this,
            [this, activeSorter](int frameCount, int leftoverBytes) {
        if (m_sorter != activeSorter) return;
        m_parsedFrames += frameCount;
        m_leftoverBytes = leftoverBytes;
        if (m_firstRefreshPending && m_isRunning) {
            m_firstRefreshPending = false;
            QTimer::singleShot(0, this, &AnalyzerPanel::updatePlots);
        }
    });
    m_sorter->start();
}

void AnalyzerPanel::onActivated() {
    if (m_hub && m_hub->isRunning() && !m_isRunning) {
        startLive();
    }
}

void AnalyzerPanel::onDeactivated() {
    if (m_isRunning) {
        stopAll();
    }
}

void AnalyzerPanel::startLive() {
    if (m_arraySpectrumShown || m_isRunning) {
        return;
    }

    // A previous run's sorter may still be draining. stopAll()'s 600+200ms
    // waits cover the sorter's 500ms queue-pop timeout in the common case;
    // this guard is the backstop for the residual one (sorter mid-chunk or
    // starved by the scheduler): its stop flag is already set, so join it
    // here before m_stopFlag / m_dataStore / m_rawQueue are rebuilt
    // underneath it (realtime/sweep pages carry the same guard).
    if (m_sorter) {
        if (m_rawQueue) m_rawQueue->wakeAll();
        if (m_sorter->isRunning() && !m_sorter->wait(1500)) {
            showNotice(QStringLiteral("上一轮分析线程尚未退出，请稍后重试"),"error");
            return;
        }
        m_sorter->deleteLater();
        m_sorter = nullptr;
    }

    syncSamplingControls();
    try {
        const auto selection=getChannels();
        m_groups=selection.first;m_channels=selection.second;
        clearAnalysis();
        setupThreads(m_channels);
    } catch(const std::exception &exc){
        m_groups.clear();m_channels.clear();clearAnalysis();
        showNotice(QString::fromUtf8(exc.what()),"warn");
        updateWorkspace();
        return;
    }
    m_isRunning=true;
    startTimer();
    showNotice({});
    updateWorkspace();
    updateSourceStatus();
}

void AnalyzerPanel::startTimer() {
    const double refreshHz = m_refreshSpin ? qMax(0.1, m_refreshSpin->value()) : 10.0;
    const int intervalMs = qMax(16, static_cast<int>(std::round(1000.0 / refreshHz)));
    m_timer.start(intervalMs);
}

void AnalyzerPanel::resetFftStats(bool clearSpectrum) {
    if(clearSpectrum){m_spectrumCache.clear();if(m_fftPlot)m_fftPlot->setSeries({});}
    // Every semantic analysis change (TDM mode/phase, stats source, fs, FFT
    // points/window/bins, pipeline rebuild, timeline reset) funnels through
    // here. Bumping the generation invalidates in-flight FFT jobs so a result
    // computed under the old settings can never land in the new ones — in
    // particular it can no longer seed the "best value" column it just reset.
    m_analysisGeneration.fetch_add(1);
    if (m_fftStats) {
        m_fftStats->resetBest();
    }
}

void AnalyzerPanel::scheduleSaveAnalyzerConfig()
{
    if (!m_cfgMgr || m_shuttingDown.load()) {
        return;
    }
    m_saveDebounceTimer.start();
}

void AnalyzerPanel::saveAnalyzerConfigNow() const {
    if (!m_cfgMgr) {
        return;
    }

    ConfigMap cfg = m_cfgMgr->load();
    ConfigSection &signal = cfg[QStringLiteral("Signal")];
    signal[QStringLiteral("sampling_rate")] = QString::number(m_cfg.samplingRate, 'g', 12);
    const double refreshHz = m_allChannelsOverviewMode
                                 ? m_overviewSavedRefreshHz
                                 : (m_refreshSpin ? m_refreshSpin->value() : m_cfg.refreshHz);
    const int wavePoints = m_allChannelsOverviewMode
                               ? m_overviewSavedWavePoints
                               : (m_wavePointsSpin ? m_wavePointsSpin->value() : m_cfg.wavePoints);
    const bool fftEnabled = m_allChannelsOverviewMode
                                ? m_overviewSavedFftEnabled
                                : (m_fftEnabledCheckbox && m_fftEnabledCheckbox->isChecked());
    signal[QStringLiteral("refresh_hz")] = QString::number(refreshHz, 'g', 12);
    signal[QStringLiteral("wave_points")] = QString::number(wavePoints);
    signal[QStringLiteral("fft_enabled")] = fftEnabled ? QStringLiteral("1") : QStringLiteral("0");
    signal[QStringLiteral("fft_points")] = QString::number(fftPointCount());
    signal[QStringLiteral("fft_window")] =
        m_fftWindowCombo ? m_fftWindowCombo->currentData().toString() : m_cfg.fftWindow;
    signal[QStringLiteral("fft_dc_bins")] = QString::number(m_fftDcBinsSpin ? m_fftDcBinsSpin->value() : m_cfg.fftDcBins);
    signal[QStringLiteral("fft_sig_bins")] = QString::number(m_fftSigBinsSpin ? m_fftSigBinsSpin->value() : m_cfg.fftSigBins);
    signal[QStringLiteral("fft_bandwidth_hz")] =
        QString::number(m_cfg.fftBandwidthHz,'g',12);
    signal[QStringLiteral("irn_gain")] =
        QString::number(m_irnGainSpin ? m_irnGainSpin->value() : m_cfg.irnGain, 'g', 12);
    signal[QStringLiteral("fft_y_mode")] =
        m_fftYModeCombo ? m_fftYModeCombo->currentData().toString() : m_cfg.fftYMode;
    signal["fft_input_reference"]=m_referenceSide->currentIndex()==1?"1":"0";
    signal["fft_log_noise_axis"]=m_noiseAxis->currentIndex()==0?"1":"0";

    ConfigSection &analyzer = cfg[QStringLiteral("Analyzer")];
    analyzer["channels"]=m_cfg.channels;
    analyzer["channel_source"]=QString::number(m_cfg.channelSource);
    analyzer["stats_source"]=m_cfg.statsSource;
    analyzer.remove("tdm_enabled");analyzer.remove("tdm_phase");
    m_cfgMgr->save(cfg);
}

void AnalyzerPanel::applyFftYAxisMode()
{
    if(!m_fftPlot)return;
    SpectrumScale scale{spectrumUnit(m_fftYModeCombo->currentData().toString()),
                        m_referenceSide->currentIndex()==1,m_irnGainSpin->value(),m_spectrumEnbw,m_noiseAxis->currentIndex()==0};
    auto displayed=m_spectrumCache;
    const double offset=scale.offset();double maximum=0;
    double minLog=INFINITY,maxLog=-INFINITY;
    for(auto &s:displayed)for(double &v:s.data){
        if(scale.logAxis()){
            v=std::isfinite(v)?9+(v+offset)/20:qQNaN();
            if(std::isfinite(v)){minLog=qMin(minLog,v);maxLog=qMax(maxLog,v);}
        }else{v=spectrumValue(scale.unit,v+offset);maximum=qMax(maximum,v);}
    }
    m_fftPlot->setAxisLabels(QStringLiteral("对数频率 (Hz)"),scale.label());
    m_fftPlot->setYLog10Labels(scale.logAxis(),scale.logAxis());
    if(scale.logAxis()){
        const double hi=std::isfinite(maxLog)?std::ceil(maxLog):4.;
        // Do not let FFT round-off far below the useful floor consume the plot.
        const double lo=std::isfinite(minLog)?qBound(hi-8.,std::floor(minLog),hi-1.):0.;
        m_fftPlot->setYRange(lo,hi);
    }else if(scale.unit==SpectrumUnit::NvDensity)m_fftPlot->setYRange(0,maximum>0?maximum*1.05:1.);
    else m_fftPlot->setYRange(scale.unit==SpectrumUnit::Dbfs?-160:-200,qMax(0.,maximum));
    m_fftPlot->setSeries(displayed);
}

void AnalyzerPanel::syncFftUiState(){
    const bool available=!m_allChannelsOverviewMode;
    const bool visible=available && m_fftEnabledCheckbox->isChecked();
    m_fftEnabledCheckbox->setEnabled(available);
    for(QWidget *editor:{static_cast<QWidget*>(m_fftPointsCombo),static_cast<QWidget*>(m_fftWindowCombo),
                         static_cast<QWidget*>(m_fftDcBinsSpin),static_cast<QWidget*>(m_fftSigBinsSpin),
                         static_cast<QWidget*>(m_fftBandwidthSpin),static_cast<QWidget*>(m_irnGainSpin),
                         static_cast<QWidget*>(m_fftYModeCombo)})
        editor->setEnabled(visible);
    m_referenceSide->setEnabled(visible && spectrumUnit(m_fftYModeCombo->currentData().toString())!=SpectrumUnit::Dbfs);
    m_noiseAxis->setEnabled(visible && spectrumUnit(m_fftYModeCombo->currentData().toString())==SpectrumUnit::NvDensity);
    m_statsSourceCombo->setEnabled(visible && m_statsSourceCombo->count()>0);
    if(!visible && m_resultsTabs->currentIndex()==0)m_resultsTabs->setCurrentIndex(1);
    m_resultsTabs->setTabEnabled(0,visible);
    m_resultsTabs->setTabVisible(0,visible);
    m_fftSection->setVisible(visible);
}

int AnalyzerPanel::maxSelectableChannels() const {
    return m_allChannelsOverviewMode ? kAllChannelCount : kMaxPlottedChannels;
}

void AnalyzerPanel::setAllChannelsOverviewMode(bool enabled){
    const QSignalBlocker b0(m_btnAllChannelsOverview), b1(m_refreshSpin), b2(m_wavePointsSpin),
                         b3(m_fftEnabledCheckbox), b4(m_tdmCheckbox), b5(m_tdmPhaseCombo);
    m_btnAllChannelsOverview->setChecked(enabled);
    if(m_allChannelsOverviewMode==enabled)return;
    m_allChannelsOverviewMode=enabled;
    if(enabled){
        m_overviewSavedRefreshHz=m_refreshSpin->value();
        m_overviewSavedWavePoints=m_wavePointsSpin->value();
        m_overviewSavedFftEnabled=m_fftEnabledCheckbox->isChecked();
        m_refreshSpin->setValue(kAllChannelRefreshHz);
        m_wavePointsSpin->setValue(kAllChannelWavePoints);
        m_fftEnabledCheckbox->setChecked(false);
        m_tdmCheckbox->setChecked(false);
    } else {
        m_refreshSpin->setValue(m_overviewSavedRefreshHz);
        m_wavePointsSpin->setValue(m_overviewSavedWavePoints);
        m_fftEnabledCheckbox->setChecked(m_overviewSavedFftEnabled);
        if(m_hub && m_hub->tdmContext()){
            m_tdmCheckbox->setChecked(m_hub->tdmContext()->enabled());
            m_tdmPhaseCombo->setCurrentIndex(m_hub->tdmContext()->pair02()?0:1);
        }
    }
    m_refreshSpin->setEnabled(!enabled);
    m_wavePointsSpin->setEnabled(!enabled);
    m_tdmCheckbox->setEnabled(!enabled);
    m_tdmPhaseCombo->setEnabled(!enabled && m_tdmCheckbox->isChecked());
    m_btnAllChannelsOverview->setText(enabled?QStringLiteral("退出 256 路预览"):QStringLiteral("256 路波形预览"));
    m_wavePlot->setMaxRenderPoints(enabled?kAllChannelRenderPoints:kAnalysisRenderPoints);
    syncSamplingControls();
    syncFftUiState();
    if(!enabled && m_fftEnabledCheckbox->isChecked())m_resultsTabs->setCurrentIndex(0);
    applyChannelSelection(true);
}

int AnalyzerPanel::fftPointCount() const
{
    return m_fftPointsCombo
               ? qMax(256, m_fftPointsCombo->currentData().toInt())
               : qMax(256, m_cfg.fftPoints);
}

void AnalyzerPanel::restartPipelineIfRunning(){
    applyChannelSelection(m_isRunning && bufferCapacity()>m_bufferCapacity);
}

void AnalyzerPanel::updateStatsSourceChoices(const QStringList &labels){
    QStringList existing;
    for(int i=0;i<m_statsSourceCombo->count();++i)existing<<m_statsSourceCombo->itemText(i);
    if(existing!=labels){
        const QSignalBlocker blocker(m_statsSourceCombo);
        m_statsSourceCombo->clear();
        m_statsSourceCombo->addItems(labels);
        if(labels.contains(m_cfg.statsSource))m_statsSourceCombo->setCurrentText(m_cfg.statsSource);
        resetFftStats();
    }
    m_statsSourceCombo->setEnabled(!m_allChannelsOverviewMode && m_fftEnabledCheckbox->isChecked() && !labels.isEmpty());
    m_fftStats->setSourceLabel(m_statsSourceCombo->currentText());
}



QStringList AnalyzerPanel::configuredOutputLabels() const {
    QStringList labels;
    if(!m_allChannelsOverviewMode){
        const bool tdm=m_tdmCheckbox->isChecked(), pair02=m_tdmPhaseCombo->currentData().toInt()==0;
        for(int adc:m_channels){
            if(!tdm)labels<<channelDisplayName({adc,-1});
            else for(int slot:observationSlots(adc,pair02))labels<<channelDisplayName({adc,slot});
        }
    }
    return labels;
}

void AnalyzerPanel::updateOutputChoices(){
    const auto labels=configuredOutputLabels();
    updateStatsSourceChoices(labels);
    updateLegend(labels);
}

void AnalyzerPanel::updateLegend(const QStringList &labels){
    if(m_legendLabels==labels)return;
    m_legendLabels=labels;
    while(m_legendLayout->count()>1){
        auto *item=m_legendLayout->takeAt(0);
        delete item->widget();
        delete item;
    }
    const bool tdm=m_tdmCheckbox->isChecked(), pair02=m_tdmPhaseCombo->currentData().toInt()==0;
    if(labels.isEmpty())return;
    int index=0;
    for(int adc:m_channels){
        const auto relativeSlots=tdm?observationSlots(adc,pair02):QVector<int>{-1};
        for(int slot:relativeSlots){
            const ObservationChannel channel{adc,slot};
            QPixmap mark(20,12);mark.fill(Qt::transparent);
            {
                QPainter paint(&mark);
                paint.setPen(QPen(traceColor(channel),2,adc==m_channels.first()?Qt::SolidLine:Qt::DashLine));
                paint.drawLine(1,6,19,6);
            }
            auto *swatch=new QLabel;
            swatch->setPixmap(mark);swatch->setFixedWidth(20);
            auto *tag=new QLabel(channelDisplayName(channel));tag->setProperty("role","caption");
            auto *item=new QWidget;
            auto *row=new QHBoxLayout(item);row->setContentsMargins(0,0,0,0);row->setSpacing(5);
            row->addWidget(swatch);row->addWidget(tag);
            m_legendLayout->insertWidget(index++,item);
        }
    }
}

QColor AnalyzerPanel::traceColor(ObservationChannel channel) const {
    const auto base=channelSignalColor(channel,m_plotBackground);
    if(channel.slot>=0 || m_channels.size()!=2 || channel.adc==m_channels.first())return base;
    const auto first=channelSignalColor({m_channels.first(),-1},m_plotBackground);
    auto distance=[&](const QColor &other){
        return qAbs(first.red()-other.red())+qAbs(first.green()-other.green())+qAbs(first.blue()-other.blue());
    };
    if(distance(base)>=95)return base;
    QColor contrasted=base;
    for(int slot=0;slot<kTdmPhaseCount;++slot){
        const auto candidate=channelSignalColor({channel.adc,slot},m_plotBackground);
        if(distance(candidate)>distance(contrasted))contrasted=candidate;
    }
    return contrasted;
}

void AnalyzerPanel::updateWorkspace(){
    const bool tdm=m_tdmCheckbox->isChecked();
    const bool local=!m_allChannelsOverviewMode && !followingFocus() && !usingSharedGroup();
    m_localEditor->setVisible(local);
    m_observationSource->setEnabled(!m_allChannelsOverviewMode && m_observationGroup);
    const auto draft=m_channelsEdit->text().trimmed();
    m_applyChannels->setEnabled(draft!=m_cfg.channels || m_observationSource->currentIndex()==SharedGroup);
    QString selection;
    if(m_allChannelsOverviewMode)selection=QStringLiteral("全部 ADC · 0–255");
    else if(followingFocus()){
        const auto f=m_observationGroup->focusedChannel();
        selection=f.valid() && (f.slot>=0)==tdm ? channelDisplayName(f):QStringLiteral("未选焦点");
    } else if(usingSharedGroup()){
        selection=QStringLiteral("%1 个 ADC").arg(m_observationGroup->adcs(tdm).size());
    } else if(draft!=m_cfg.channels)selection=QStringLiteral("未应用");
    else if(m_observationSource->currentIndex()==SharedGroup)selection=QStringLiteral("本页备用");
    m_selectionSummary->setText(selection);m_selectionSummary->setToolTip(selection);

    const double fs=sourceSampleRate()/(tdm?kTdmPhaseCount:1);
    const QString rate=fs>=1000?QStringLiteral("%1 kS/s").arg(fs/1000,0,'g',7)
                               :QStringLiteral("%1 S/s").arg(fs,0,'g',7);
    const auto mode=m_allChannelsOverviewMode?QStringLiteral("全阵 ADC 原始波形"):
                   tdm?QStringLiteral("TDM 相对槽"):QStringLiteral("直采");
    const int points=m_wavePointsSpin->value();
    QString context=QStringLiteral("%1   ·   %2 / 路   ·   时窗 %3 ms").arg(mode,rate)
        .arg((points-1)*1000./qMax(1.,fs),0,'g',5);
    if(m_fftEnabledCheckbox->isChecked() && !m_allChannelsOverviewMode)
        context+=QStringLiteral("   ·   FFT %1 / %2   ·   Δf %3 Hz").arg(fftPointCount())
                 .arg(m_fftWindowCombo->currentText()).arg(fs/fftPointCount(),0,'g',5);
    else if(m_allChannelsOverviewMode)context+=QStringLiteral("   ·   0.5 Hz 刷新   ·   无频谱");
    else context+=QStringLiteral("   ·   无频谱");
    m_analysisContext->setText(context);
}

double AnalyzerPanel::sourceSampleRate() const {
    return m_hub && m_hub->isRunning()?m_hub->sampleRate():m_fsSpin->value();
}

void AnalyzerPanel::syncSamplingControls(){
    const bool active=m_hub && m_hub->isRunning();
    const double fs=active?m_hub->sampleRate():m_cfg.samplingRate;
    const QSignalBlocker sample(m_fsSpin), bw(m_fftBandwidthSpin);
    m_fsSpin->setRange(qMin(1000.,fs),qMax(1000000.,fs));
    m_fsSpin->setValue(fs);m_fsSpin->setEnabled(!active);
    m_fftBandwidthSpin->setMaximum(fs/(m_tdmCheckbox->isChecked()?2.0*kTdmPhaseCount:2.0));
    m_fftBandwidthSpin->setValue(m_cfg.fftBandwidthHz);
    updateWorkspace();
}

int AnalyzerPanel::bufferCapacity() const {
    if(m_allChannelsOverviewMode)return qMax(kAllChannelWavePoints*4,4096);
    return qMax(qMax(m_wavePointsSpin->value(),fftPointCount())*8,65536);
}

void AnalyzerPanel::showNotice(const QString &text,const char *state){
    m_statusLabel->setText(text);
    if(m_statusLabel->property("state")!=state){
        m_statusLabel->setProperty("state",state);
        m_statusLabel->style()->unpolish(m_statusLabel);m_statusLabel->style()->polish(m_statusLabel);
    }
    m_statusLabel->setVisible(!text.isEmpty());
}

void AnalyzerPanel::updateSourceStatus(){
    QString text=QStringLiteral("采集待机");
    if(m_hub){
        switch(m_hub->state()){
        case SessionHub::State::Live:text=QStringLiteral("实时接收");break;
        case SessionHub::State::ConnectingLive:text=QStringLiteral("正在连接");break;
        case SessionHub::State::ReplayReady:text=QStringLiteral("回放就绪");break;
        case SessionHub::State::ReplayPlaying:text=QStringLiteral("正在回放");break;
        case SessionHub::State::ReplayPaused:text=QStringLiteral("回放已暂停");break;
        case SessionHub::State::Stopping:text=QStringLiteral("正在停止");break;
        case SessionHub::State::Error:text=QStringLiteral("会话异常");break;
        default:break;
        }
        if(m_hub->isRunning())text+=QStringLiteral("   /   源帧 %1").arg(QLocale().toString(m_hub->currentFrameIndex()));
        const auto stats=m_hub->statistics();
        m_lossStatus->setText(QStringLiteral("上游缺帧  %1    ·    入口丢帧  %2    ·    订阅丢帧  %3")
            .arg(stats.upstreamMissingFrames).arg(stats.ingressDroppedFrames).arg(stats.subscriberDroppedFrames));
        const bool loss=stats.upstreamMissingFrames || stats.ingressDroppedFrames || stats.subscriberDroppedFrames;
        if(m_lossStatus->property("loss").toBool()!=loss){
            m_lossStatus->setProperty("loss",loss);m_lossStatus->style()->unpolish(m_lossStatus);m_lossStatus->style()->polish(m_lossStatus);
        }
    }
    m_sourceStatus->setText(text);
}

void AnalyzerPanel::clearAnalysis(){
    m_spectrumCache.clear();
    m_wavePlot->setSeries({});m_wavePlot->resetViewZoom();
    m_fftPlot->setSeries({});m_fftPlot->resetViewZoom();
    m_timeStats->reset();
    resetFftStats();
    updateOutputChoices();
}

void AnalyzerPanel::stopAll() {
    if (m_hub) {
        m_hub->removeSubscriber(m_rawQueue);
    }
    if (m_stopFlag) {
        m_stopFlag->store(true);
    }
    if (m_rawQueue) {
        m_rawQueue->wakeAll();
    }
    if (m_timer.isActive()) {
        m_timer.stop();
    }

    m_isRunning = false;
    m_firstRefreshPending = false;
    m_processEnabledAtomic.store(false);
    bool allStopped = true;
    if (m_sorter) {
        // The sorter's queue-pop timeout is 500ms; wait past it so a worker
        // idling in pop() gets a chance to observe the stop flag.
        if (!m_sorter->wait(600)) {
            m_rawQueue->wakeAll();
            m_sorter->wait(200);
        }
        if (!m_sorter->isRunning()) {
            m_sorter->deleteLater();
            m_sorter = nullptr;
        } else {
            allStopped = false;
        }
    }

    if (m_saveDebounceTimer.isActive()) {
        m_saveDebounceTimer.stop();
        saveAnalyzerConfigNow();
    }
    m_analysisGeneration.fetch_add(1);
    if(!allStopped)showNotice(QStringLiteral("分析线程未能及时停止"),"error");
    updateSourceStatus();
}

void AnalyzerPanel::updatePlots() {
    if (!m_isRunning) {
        return;
    }
    updateSourceStatus();
    if (m_stopFlag && m_stopFlag->load()) {
        stopAll();
        return;
    }
    if (m_channels.isEmpty()) {
        return;
    }

    const bool allOverview = m_allChannelsOverviewMode;
    const bool tdmMode = !allOverview && m_tdmCheckbox && m_tdmCheckbox->isChecked();
    const bool fftEnabled = !allOverview && (!m_fftEnabledCheckbox || m_fftEnabledCheckbox->isChecked());
    const bool evenSampleIsFirstLocalEle = !m_tdmPhaseCombo || m_tdmPhaseCombo->currentData().toInt() == 0;
    const int baseWavePoints = allOverview ? kAllChannelWavePoints : m_wavePointsSpin->value();
    const int waveN = tdmMode ? baseWavePoints * kTdmPhaseCount : baseWavePoints;
    const int fftN = tdmMode ? fftPointCount() * kTdmPhaseCount : fftPointCount();
    const double fs=sourceSampleRate();
    const double plotFs = tdmMode ? fs / kTdmPhaseCount : fs;
    const bool doFft = fftEnabled && !m_fftBusy.load() && !m_shuttingDown.load();
    m_wavePlot->setXRange(0.0, static_cast<double>(qMax(1, waveN - 1)) / qMax(1.0, fs));
    if (fftEnabled) {
        // fftN counts raw samples before the four-phase TDM split; each ELE's FFT runs
        // over fftPointCount() samples at plotFs, so that is the bin spacing.
        const double firstPositiveBinHz =
            plotFs / static_cast<double>(qMax(1, fftPointCount()));
        m_fftPlot->setXRange(firstPositiveBinHz, plotFs / 2.0);
    }

    updateOutputChoices();
    const QString statsSourceLabel=m_statsSourceCombo->currentText();
    QVector<WaveformWidget::PlotSeries> waveSeries;
    QVector<FftInput> fftInputs;
    int maxBuffered=0;
    for(int adc:m_channels){
        const auto buf=m_dataStore.sharedBuffer(adc);
        if(!buf)continue;
        const auto [waveFirst,waveRaw]=buf->getLatest(waveN);
        maxBuffered=qMax(maxBuffered,int(waveRaw.size()));
        const auto style=allOverview || adc==m_channels.first()?Qt::SolidLine:Qt::DashLine;
        auto color=[&](int slot){
            return allOverview?QColor::fromHsv((adc*47)%360,150,215):traceColor({adc,slot});
        };
        auto addWave=[&](int slot,const QVector<double> &values,qint64 first,int stride){
            if(values.isEmpty())return;
            WaveformWidget::PlotSeries series;
            series.data=values;series.color=color(slot);series.lineStyle=style;
            series.label=channelDisplayName({adc,slot});
            series.xData.reserve(values.size());
            for(qsizetype i=0;i<values.size();++i)series.xData.append((first-waveFirst+i*stride)/fs);
            waveSeries.append(series);
        };
        const auto relativeSlots=tdmMode?observationSlots(adc,evenSampleIsFirstLocalEle):QVector<int>{};
        if(tdmMode){
            for(const auto &lane:splitTdmSeries(waveFirst,waveRaw,relativeSlots))addWave(lane.localEle,lane.data,lane.first,kTdmPhaseCount);
        } else addWave(-1,convertAdcValues(waveRaw),waveFirst,1);

        if(!doFft)continue;
        const auto [fftFirst,fftRaw]=buf->getLatestExact(fftN);
        if(fftRaw.isEmpty())continue;
        if(tdmMode){
            for(const auto &lane:splitTdmSeries(fftFirst,fftRaw,relativeSlots))
                if(!lane.data.isEmpty())fftInputs.append({lane.data,{adc,lane.localEle},color(lane.localEle),style});
        } else fftInputs.append({convertAdcValues(fftRaw),{adc,-1},color(-1),style});
    }
    m_wavePlot->setSeries(waveSeries);
    if(waveSeries.isEmpty())m_timeStats->reset();
    else m_timeStats->updateStats(summarizeMultiChannelStats(waveSeries));
    m_lastBufferSamples=maxBuffered;
    m_sourceStatus->setToolTip(QStringLiteral("解析 %1 帧 · 最近缓存 %2 帧 · 残余 %3 B").arg(m_parsedFrames)
        .arg(m_lastBufferSamples).arg(m_leftoverBytes));

    if(doFft && std::none_of(fftInputs.cbegin(),fftInputs.cend(),[&](const FftInput &input){
        return channelDisplayName(input.channel)==statsSourceLabel;
    })) {
        m_fftStats->invalidateCurrent(QStringLiteral("等待该路 %1 点").arg(fftPointCount()));
    }

    // Launch async FFT for all channels (off UI thread)
    if (doFft && !m_fftBusy.load() && !fftInputs.isEmpty()) {
        m_fftBusy.store(true);
        const double capturedFs = plotFs;
        FftAnalysisConfig fftCfg;
        fftCfg.window = m_fftWindowCombo ? m_fftWindowCombo->currentData().toString() : QStringLiteral("hann");
        fftCfg.dcBins = m_fftDcBinsSpin ? m_fftDcBinsSpin->value() : 5;
        fftCfg.signalBins = m_fftSigBinsSpin ? m_fftSigBinsSpin->value() : 5;
        const double requestedBandwidth = m_fftBandwidthSpin ? m_fftBandwidthSpin->value() : (plotFs / 2.0);
        const double minBandwidth = plotFs / static_cast<double>(qMax(1, fftN));
        const double capturedBandwidth = qBound(minBandwidth, requestedBandwidth, plotFs / 2.0);
        const double capturedIrnGain = qMax(0.001, m_irnGainSpin ? m_irnGainSpin->value() : m_cfg.irnGain);
        const quint64 capturedEpoch = m_timelineEpoch.load();
        const quint64 capturedGeneration = m_analysisGeneration.load();

        QPointer<AnalyzerPanel> self(this);
        m_fftFuture = QtConcurrent::run([self, fftInputs, capturedFs, capturedBandwidth, capturedIrnGain, statsSourceLabel, fftCfg, capturedEpoch, capturedGeneration]() {
            QVector<WaveformWidget::PlotSeries> fftResults;
            bool hasStats = false;
            QString statsError;
            FftStats firstStats;
            double enbwHz=1.;

            for (const auto &input : fftInputs) {
                if (!self || self->m_shuttingDown.load()) {
                    return;
                }
                const QString name=channelDisplayName(input.channel);
                const bool selected=name==statsSourceLabel;
                const SndrResult r=calSndr(input.data,capturedFs,capturedBandwidth,fftCfg);
                if(!r.ok && selected)statsError=r.error;
                if (!r.fftData.isEmpty()) {
                    QVector<double> fftDb;
                    fftDb.reserve(r.fftData.size());
                    enbwHz=r.enbwHz;
                    // calSndr returns the nonnegative half of a two-sided PSD, excluding Nyquist.
                    for(int bin=0;bin<r.fftData.size();++bin){
                        const double p=r.fftData[bin]*(bin==0?1.:2.);
                        fftDb.push_back(p>0?10*std::log10(p):-std::numeric_limits<double>::infinity());
                    }
                    WaveformWidget::PlotSeries s;
                    s.data = fftDb;
                    s.xData = r.fftFreq;
                    s.color = input.color;
                    s.label=name;s.lineStyle=input.style;
                    fftResults.push_back(s);

                    if (selected && r.ok) {
                        firstStats.fin = r.fin;
                        firstStats.sndr = r.sndrDb;
                        firstStats.enob = r.enob;
                        firstStats.snr = r.snrDb;
                        firstStats.sfdr = r.sfdrDb;
                        firstStats.thd = r.thdDb;
                        firstStats.thdOdd = r.thdOddDb;
                        firstStats.thdEven = r.thdEvenDb;
                        firstStats.irnPower = r.irnPowerDb;
                        firstStats.irn = r.irn / capturedIrnGain * 1e6;
                        firstStats.fom = r.fomDb;
                        hasStats = true;
                    }
                }
            }

            if (!self) {
                return;
            }
            QMetaObject::invokeMethod(self, [self, fftResults, hasStats, firstStats, statsError, statsSourceLabel, capturedEpoch, capturedGeneration, enbwHz]() {
                if (!self) {
                    return;
                }
                if (self->m_shuttingDown.load()) {
                    self->m_fftBusy.store(false);
                    return;
                }
                if (self->m_timelineEpoch.load() != capturedEpoch) {
                    self->m_fftBusy.store(false);
                    return;
                }
                // One generation counter covers every semantic change (TDM
                // mode/phase, stats source, fs, FFT settings, display unit):
                // results computed under old settings are discarded whole.
                if (self->m_analysisGeneration.load() != capturedGeneration) {
                    self->m_fftBusy.store(false);
                    return;
                }
                const bool stillEnabled = !self->m_fftEnabledCheckbox || self->m_fftEnabledCheckbox->isChecked();
                if (!stillEnabled) {
                    self->m_fftBusy.store(false);
                    return;
                }
                self->m_spectrumCache=fftResults;self->m_spectrumEnbw=enbwHz;
                self->applyFftYAxisMode();
                if (hasStats && self->m_fftStats) {
                    self->m_fftStats->setSourceLabel(statsSourceLabel);
                    self->m_fftStats->updateStats(firstStats);
                } else if (self->m_fftStats) {
                    self->m_fftStats->invalidateCurrent(statsError.isEmpty()
                        ? QStringLiteral("等待该路 FFT 数据") : QStringLiteral("当前指标不可用"),statsError);
                }
                self->m_fftBusy.store(false);
            }, Qt::QueuedConnection);
        });
    }
}

void AnalyzerPanel::stopAcquisition() {
    stopAll();
}

void AnalyzerPanel::shutdown() {
    m_shuttingDown.store(true);
    if(m_arraySpectrum)m_arraySpectrum->shutdown();
    if (m_saveDebounceTimer.isActive()) {
        m_saveDebounceTimer.stop();
        saveAnalyzerConfigNow();
    }
    stopAll();
    for (QThread *thread : {static_cast<QThread *>(m_sorter)}) {
        if (thread && thread->isRunning()) {
            thread->wait();
        }
    }
    if (m_fftFuture.isRunning()) {
        m_fftFuture.waitForFinished();
    }
    m_fftBusy.store(false);
}

void AnalyzerPanel::setSessionHub(SessionHub *hub) {
    m_hub = hub;
    m_arraySpectrum->setHub(hub);
    if (!m_hub) return;
    connect(m_hub,&SessionHub::stateChanged,this,[this](){
        syncSamplingControls();
        updateSourceStatus();
    });
    syncSamplingControls();
    updateSourceStatus();
    if (TdmContext *tdm = m_hub->tdmContext()) {
        applyGlobalTdmState(tdm->enabled(), tdm->pair02());
        connect(tdm, &TdmContext::changed, this, &AnalyzerPanel::applyGlobalTdmState);
    }
    connect(m_hub, &SessionHub::connectionStateChanged, this, [this](bool connected) {
        if(!connected && m_isRunning)showNotice(QStringLiteral("采集连接已断开"),"warn");
    });
    connect(m_hub,
            &SessionHub::timelineReset,
            this,
            [this](quint64 epoch, qint64 targetFrame) {
        resetTimelineState(epoch, targetFrame);
    });
}

void AnalyzerPanel::applyGlobalTdmState(bool enabled, bool evenFirst) {
    // Overview mode forces the TDM display off locally; the global state is
    // re-applied when the overview is exited.
    if (m_allChannelsOverviewMode) {
        return;
    }
    if (m_tdmCheckbox) {
        const QSignalBlocker blocker(m_tdmCheckbox);
        m_tdmCheckbox->setChecked(enabled);
    }
    if (m_tdmPhaseCombo) {
        const QSignalBlocker blocker(m_tdmPhaseCombo);
        m_tdmPhaseCombo->setCurrentIndex(evenFirst ? 0 : 1);
        m_tdmPhaseCombo->setEnabled(enabled);
    }
    syncSamplingControls();
    applyChannelSelection();
}

void AnalyzerPanel::resetTimelineState(quint64 epoch, qint64 targetFrame)
{
    m_timelineEpoch.store(epoch);
    // Seek barrier: SorterWorker keeps running and drops stale chunks itself
    // (epoch check); pending FFT results are discarded by the same epoch on
    // arrival. Only the store and plots need clearing here.
    if (m_rawQueue) m_rawQueue->clear();
    if (!m_channels.isEmpty()) {
        m_dataStore.reset(m_channels,bufferCapacity(),targetFrame,epoch);
        m_bufferCapacity=bufferCapacity();
    }
    clearAnalysis();
    updateSourceStatus();
    m_parsedFrames = 0;
    m_leftoverBytes = 0;
    m_lastBufferSamples = 0;
    m_firstRefreshPending = m_isRunning;
}

void AnalyzerPanel::setPlotTheme(const QMap<QString, QString> &palette) {
    m_arraySpectrum->setTheme(palette);
    m_wavePlot->setPaletteColors(palette);
    m_fftPlot->setPaletteColors(palette);
    m_plotBackground=QColor(palette.value("plotBg",m_plotBackground.name()));
    if(!m_legendLabels.isEmpty()){auto labels=std::move(m_legendLabels);m_legendLabels.clear();updateLegend(labels);}
    updatePlots();
}

void AnalyzerPanel::onGetChannelAddress() {
    const auto channels=m_channelState->selectedGlobalChannels();
    if(channels.isEmpty() || channels.size()>kMaxPlottedChannels){
        showNotice(channels.isEmpty()?QStringLiteral("接线图没有选中 ADC")
            :QStringLiteral("接线图选了 %1 个 ADC；分析器最多载入 2 个").arg(channels.size()),"warn");
        return;
    }
    if(m_allChannelsOverviewMode)setAllChannelsOverviewMode(false);
    QStringList text;
    for(int ch:channels)text<<QString::number(ch);
    m_channelsEdit->setText(text.join(','));
    applyLocalChannels();
}


}  // namespace ccv2
