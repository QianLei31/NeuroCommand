#include "ui/widgets/observation_window.h"
#include "ui/observation_controls.h"
#include "ui/channel_presentation.h"
#include <QPushButton>
#include "ui/widgets/sweep_waveform_view.h"
#include "ui/widgets/spike_grid_view.h"
#include "signal/spike_snippet_store.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QSplitter>
#include <QLineEdit>
#include <QComboBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QLabel>
#include <QStyle>
#include <QSignalBlocker>
#include <QScrollArea>
#include <QRegularExpression>
#include <QFrame>
#include <QTimer>
#include <QGroupBox>
#include <cmath>
namespace ccv2 {

ObservationWindow::ObservationWindow(QWidget *parent):QDialog(parent,Qt::Window) {
    setWindowTitle(QStringLiteral("固定观察组 · 连续时域 / Spike"));resize(1440,900);setMinimumSize(980,650);
    setObjectName(QStringLiteral("observationWindow"));
    auto *layout=new QVBoxLayout(this);layout->setContentsMargins(8,8,8,8);layout->setSpacing(6);
    auto *heading=new QHBoxLayout;
    auto *title=new QLabel(QStringLiteral("固定通道"));title->setProperty("role","field-label");heading->addWidget(title);
    m_summary=new QLabel;m_summary->setProperty("role","caption");m_summary->setWordWrap(true);
    m_summary->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);heading->addWidget(m_summary,1);
    auto *bar=new QHBoxLayout;bar->setSpacing(8);
    m_edit=new QLineEdit;m_edit->setPlaceholderText(QStringLiteral("编号列表，例如 0,8,16-23"));
    auto *apply=new QPushButton(QStringLiteral("应用通道"));apply->setProperty("variant","primary");
    m_count=new QComboBox;for(int n:{8,16,32})m_count->addItem(QStringLiteral("%1 路/页").arg(n),n);
    m_page=new QSpinBox;m_page->setPrefix(QStringLiteral("页 "));m_page->setMinimum(1);
    m_freeze=new QCheckBox(QStringLiteral("同步冻结"));
    auto *reset=plotButton(PlotTool::ResetZoom);compactPlotButton(reset);
    reset->setAccessibleName(QStringLiteral("复位缩放"));reset->setToolTip(QStringLiteral("复位时域框选，继续显示"));
    heading->addWidget(m_count);heading->addWidget(m_page);heading->addWidget(m_freeze);heading->addWidget(reset);layout->addLayout(heading);
    m_localEditor=new QWidget;bar->setContentsMargins(0,0,0,0);m_localEditor->setLayout(bar);
    bar->addWidget(new QLabel(QStringLiteral("本页通道")));bar->addWidget(m_edit,1);bar->addWidget(apply);layout->addWidget(m_localEditor);
    m_status=new QLabel;m_status->setProperty("role","status-line");m_status->setWordWrap(true);layout->addWidget(m_status);
    auto *split=new QSplitter; m_wave=new SweepWaveformView;auto *right=new QWidget;m_grid=new QGridLayout(right);m_grid->setSpacing(4);
    m_wave->setInputReferredVoltage(true);
    m_grid->setContentsMargins(0,0,0,0);m_grid->setSpacing(5);
    auto *scroll=new QScrollArea;scroll->setWidget(right);scroll->setWidgetResizable(true);
    auto *leftWrap=new QWidget;auto *leftLayout=new QVBoxLayout(leftWrap);leftLayout->setContentsMargins(0,0,10,0);
    auto *leftTitle=new QLabel(QStringLiteral("连续时域"));leftTitle->setProperty("role","field-label");leftLayout->addWidget(leftTitle);leftLayout->addWidget(m_wave,1);
    auto *rightWrap=new QWidget;auto *rightLayout=new QVBoxLayout(rightWrap);rightLayout->setContentsMargins(10,0,0,0);
    auto *rightTitle=new QLabel(QStringLiteral("Spike 片段"));rightTitle->setProperty("role","field-label");rightLayout->addWidget(rightTitle);rightLayout->addWidget(scroll,1);
    split->addWidget(leftWrap);split->addWidget(rightWrap);split->setSizes({620,760});split->setChildrenCollapsible(false);layout->addWidget(split,1);
    m_palette={{"plotBg","#11111b"},{"grid","#313244"},{"minorGrid","#252536"},{"axis","#a6adc8"},{"border","#45475a"},{"wave","#a6e3a1"}};m_wave->setThemePalette(m_palette);
    connect(reset,&QPushButton::clicked,m_wave,&SweepWaveformView::resetZoom);
    connect(m_count,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](){rebuild();});
    connect(m_page,qOverload<int>(&QSpinBox::valueChanged),this,[this](){rebuild();});
    connect(m_wave,&SweepWaveformView::channelPicked,this,&ObservationWindow::channelSelected);
    connect(this,&ObservationWindow::channelSelected,this,&ObservationWindow::focusChannel);
    auto edit=[this](){
        QVector<int> ids;const int limit=m_tdm?1024:256;
        for(const auto &token:m_edit->text().split(QRegularExpression("[,;\\s]+"),Qt::SkipEmptyParts)) {
            const auto pair=token.split('-');bool a=false,b=false;
            int lo=pair.value(0).toInt(&a),hi=pair.size()==1?lo:pair.value(1).toInt(&b);
            if(pair.size()==1)b=a;
            if(pair.size()>2||!a||!b||lo<0||hi<lo||hi>=limit||hi-lo>127){setStatus(QStringLiteral("编号无效，原观察组未改变"));return;}
            for(int n=lo;n<=hi;++n)if(!ids.contains(n))ids<<n;
        }
        if(ids.size()>128){setStatus(QStringLiteral("最多固定128路，原观察组未改变"));return;}
        emit groupEdited(ids);
    };
    connect(apply,&QPushButton::clicked,this,edit);connect(m_edit,&QLineEdit::returnPressed,this,edit);
}
void ObservationWindow::setSharedMode(bool shared){
    if(m_sharedMode==shared)return;
    m_sharedMode=shared;
    m_localEditor->setVisible(!shared);
    rebuild();
}
void ObservationWindow::setGroup(const QVector<int> &ids,bool tdm){
    if(m_ids==ids && m_tdm==tdm)return;
    m_ids=ids;m_tdm=tdm;QStringList s;for(int n:ids)s<<QString::number(n);
    m_edit->setText(s.join(','));rebuild();
}
QVector<int> ObservationWindow::visibleIds() const {return m_ids.mid((m_page->value()-1)*m_count->currentData().toInt(),m_count->currentData().toInt());}
void ObservationWindow::setSource(SpikeSnippetStore *store,double fs,int pre,double scaleUv){
    if(m_store==store && m_fs==fs && m_pre==pre && m_scale==scaleUv)return;
    m_store=store;m_fs=fs;m_pre=pre;m_scale=scaleUv;rebuild();
}
void ObservationWindow::setStatus(const QString &text){m_status->setText(text);}
void ObservationWindow::setWaveTheme(const QMap<QString,QString> &palette){
    m_palette=palette;m_wave->setThemePalette(m_palette);rebuild();
}
void ObservationWindow::focusChannel(int id){
    m_focus=id;
    const int index=m_ids.indexOf(id);
    if(index>=0)m_page->setValue(index/m_count->currentData().toInt()+1);
    m_wave->setHighlightedChannel(id);
    const auto ids=visibleIds();
    for(int i=0;i<m_tiles.size();++i){
        auto *tile=m_tiles[i];tile->setProperty("selected",ids.value(i,-1)==id);
        tile->style()->unpolish(tile);tile->style()->polish(tile);
    }
}
void ObservationWindow::rebuild(){
    const QSignalBlocker blocker(m_page);m_page->setMaximum(qMax(1,int((m_ids.size()+m_count->currentData().toInt()-1)/m_count->currentData().toInt())));
    for(auto *tile:m_tiles){m_grid->removeWidget(tile);delete tile;}m_tiles.clear();m_cells.clear();m_cellStats.clear();
    for(int row=0;row<m_grid->rowCount();++row)m_grid->setRowStretch(row,0);
    m_summary->setText(QStringLiteral("%1 路 · %2 kS/s/路 · 输入等效 ±%3 µV · %4")
        .arg(m_ids.size()).arg(m_fs/1000,0,'g',6).arg(m_scale*.5,0,'g',5)
        .arg(m_tdm?QStringLiteral("TDM 相对槽"):QStringLiteral("ADC")));
    m_edit->setToolTip(m_tdm?QStringLiteral("本页自选使用检测编号（含手工偏移），图中标注为 ADC 和源相对槽。"):QStringLiteral("本页自选使用 ADC 编号 0–255"));
    const auto ids=visibleIds();m_wave->setChannelPrefix(QStringLiteral("ADC"));m_wave->setRelativeSlotLabels(m_tdm,m_offset);m_wave->setChannels(ids);m_wave->setSampleRate(m_fs);m_wave->setTimeSpanSeconds(1);m_wave->setVoltageMid(0);m_wave->setYFullScaleVolts(m_scale*1e-6);
    QVector<QColor> colors;const int cols=ids.size()>16?4:ids.size()>8?3:2;
    for(int i=0;i<ids.size();++i){
        const int id=ids[i];auto *tile=new QFrame;tile->setObjectName("observationTile");auto *tileLayout=new QVBoxLayout(tile);tileLayout->setContentsMargins(8,5,5,3);tileLayout->setSpacing(2);
        auto *tileHeader=new QHBoxLayout;auto *cell=new SpikeGridView;cell->setMinimumSize(120,110);cell->setStore(m_store);cell->setFocusLane(id);cell->setTimebase(m_fs,m_pre);cell->setYFullScaleMicrovolts(m_scale);cell->setFadeEnabled(true);
        const auto channel=sourceChannelForLane(id,m_tdm,m_offset);
        const QColor color=channelSignalColor(channel,QColor(m_palette.value("plotBg")));colors<<color;auto palette=m_palette;palette["wave"]=color.name();cell->setThemePalette(palette);cell->setCompactAxes(true);
        const QString name=channelDisplayName(channel);
        cell->setToolTip(m_tdm?QStringLiteral("%1 · 检测编号 %2 · 手工偏移 +%3（非物理电极标定）").arg(name).arg(id).arg(m_offset):name);
        // Focused cell title and click identity are independent of grid position.
        auto *label=new QLabel(name);label->setToolTip(cell->toolTip());
        label->setObjectName(QStringLiteral("observationChannelTitle"));
        label->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);
        label->setStyleSheet(QStringLiteral("color:%1;font-weight:600;font-size:12px;").arg(color.name()));
        label->setMinimumWidth(qMax(80,label->sizeHint().width()));
        auto *stats=new QLabel(QStringLiteral("0 次"));stats->setProperty("role","caption");m_cellStats<<stats;
        auto *remove=plotButton(PlotTool::Remove);remove->setProperty("variant","secondary");
        remove->setObjectName("observationRemove");remove->setToolTip(QStringLiteral("从本页观察名单移除 %1").arg(id));
        remove->setAccessibleName(remove->toolTip());
        remove->setVisible(!m_sharedMode);
        connect(remove,&QPushButton::clicked,this,[this,id](){auto ids=m_ids;ids.removeAll(id);QTimer::singleShot(0,this,[this,ids](){emit groupEdited(ids);});});
        tileHeader->addWidget(label,1);tileHeader->addWidget(stats);tileHeader->addWidget(remove);tileLayout->addLayout(tileHeader);tileLayout->addWidget(cell,1);
        connect(cell,&SpikeGridView::laneClicked,this,[this,id](int){emit channelSelected(id);});
        m_grid->addWidget(tile,i/cols,i%cols);m_grid->setRowStretch(i/cols,1);m_tiles<<tile;m_cells<<cell;
    }
    m_wave->setSeriesColors(colors);
    m_wave->setHighlightedChannel(m_focus);
    for(int i=0;i<m_tiles.size();++i)m_tiles[i]->setProperty("selected",ids[i]==m_focus);
}
void ObservationWindow::append(const QVector<int> &ids,const QVector<QVector<double>> &samples){
    if(!isVisible()||m_freeze->isChecked())return;
    QVector<QVector<double>> visible;for(int id:visibleIds()){const int i=ids.indexOf(id);if(i<0||i>=samples.size())return;visible<<samples[i];}
    if(!visible.isEmpty())m_wave->appendBatch(visible);
}
void ObservationWindow::refresh(){if(isVisible()&&!m_freeze->isChecked()){const auto ids=visibleIds();for(int i=0;i<m_cells.size();++i){m_cells[i]->pullNewSnippets();if(m_store)m_cellStats[i]->setText(QStringLiteral("%1 次").arg(m_store->totalSpikes(ids[i])));}}}
void ObservationWindow::clearData(){m_wave->resetSweep();for(auto *cell:m_cells)cell->clearTraces();}
}
