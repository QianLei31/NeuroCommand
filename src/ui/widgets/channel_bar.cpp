#include "ui/widgets/channel_bar.h"

#include <QMenu>
#include <QButtonGroup>
#include <QHeaderView>
#include <QScrollBar>
#include <QTreeWidget>
#include <QToolButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <cmath>
#include "core/observation_group.h"
#include "core/tdm_context.h"
#include "service/session_hub.h"
#include "ui/observation_controls.h"
#include "ui/channel_presentation.h"
#include "ui/widgets/activity_map_view.h"

namespace ccv2 {
namespace {
ObservationChannel itemChannel(const QTreeWidgetItem *item) {
    return item?ObservationChannel{item->data(0,Qt::UserRole).toInt(),item->data(1,Qt::UserRole).toInt()}:ObservationChannel{};
}
QFrame *sectionRule(){
    auto *line=new QFrame;
    line->setObjectName("channelRule");line->setFixedHeight(1);
    return line;
}
}

ChannelBar::ChannelBar(SessionHub *hub, ObservationGroup *group, QWidget *parent)
    : QWidget(parent), m_hub(hub), m_group(group), m_map(new ActivityMapView(this)),
      m_queue(std::make_shared<ThreadSafeQueue<QByteArray>>(64)),
      m_state(std::make_shared<RealtimeStreamState>()) {
    setObjectName("channelBar");
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0,0,0,0);
    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    outer->addWidget(scroll);
    auto *body = new QWidget;
    body->setProperty("role","page-control-panel");
    scroll->setWidget(body);
    auto *layout = new QVBoxLayout(body);
    layout->setContentsMargins(14,10,14,10);
    layout->setSpacing(7);
    auto *sourceRow=new QHBoxLayout;
    sourceRow->setSpacing(4);
    auto *sourceGroup=new QButtonGroup(this);
    auto *direct=m_directMode=new QPushButton(QStringLiteral("设为直采"));
    auto *tdm=m_tdmMode=new QPushButton(QStringLiteral("设为 TDM"));
    direct->setObjectName("channelModeDirect");
    tdm->setObjectName("channelModeTdm");
    for(auto *button:{direct,tdm}){
        button->setProperty("role","channel-mode");
        button->setCheckable(true);
        sourceGroup->addButton(button);
        sourceRow->addWidget(button,1);
    }
    layout->addLayout(sourceRow);
    m_modeStatus=new QLabel(QStringLiteral("板端模式未核验"));
    m_modeStatus->setObjectName("channelModeStatus");
    m_modeStatus->setProperty("role","caption");
    m_modeStatus->setWordWrap(true);
    layout->addWidget(m_modeStatus);

    auto *heading = new QHBoxLayout;
    auto *mode = new QLabel;
    mode->setObjectName("channelModeHeading");
    auto *metric = new QComboBox;
    metric->setObjectName("channelMetric");
    metric->setAccessibleName(QStringLiteral("通道活动指标"));
    metric->addItems({QStringLiteral("AC RMS"),QStringLiteral("峰峰值"),QStringLiteral("均值"),QStringLiteral("饱和")});
    heading->addWidget(mode,1);heading->addWidget(metric);
    layout->addLayout(heading);


    layout->addWidget(m_map);
    auto *slotKey=new QLabel;
    slotKey->setObjectName("channelSlotLegend");
    slotKey->setProperty("role","caption");
    slotKey->setAlignment(Qt::AlignCenter);
    layout->addWidget(slotKey);
    layout->addWidget(sectionRule());

    auto *row = new QHBoxLayout;
    auto *focus = new QLabel;
    focus->setObjectName("channelFocusName");
    focus->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    auto *value = new QLabel;
    value->setObjectName("channelReading");value->setWordWrap(true);
    value->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    auto *pin = plotButton(PlotTool::Pin);
    pin->setObjectName("pinFocusedChannel");
    compactPlotButton(pin);
    pin->setCheckable(true);
    row->addWidget(focus,1);row->addWidget(pin);
    layout->addLayout(row);
    auto *readout=new QHBoxLayout;
    auto *measure=new QLabel(metric->currentText());measure->setProperty("role","caption");
    readout->addWidget(value,1);readout->addWidget(measure);
    layout->addLayout(readout);layout->addWidget(sectionRule());
    connect(metric,&QComboBox::currentTextChanged,measure,&QLabel::setText);

    auto *actions = new QHBoxLayout;
    auto *list = new QToolButton;
    list->setPopupMode(QToolButton::InstantPopup);
    auto *menu = new QMenu(list);
    list->setMenu(menu);
    auto *popout = new QToolButton;
    setPlotTool(popout,PlotTool::Observe);
    popout->setText(QStringLiteral("独立观察"));
    popout->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    popout->setAccessibleName(QStringLiteral("打开独立观察窗"));
    popout->setToolTip(popout->accessibleName());
    actions->addWidget(list);actions->addStretch();actions->addWidget(popout);
    layout->addLayout(actions);
    m_pins=new QTreeWidget;
    m_pins->setObjectName("channelPins");m_pins->setAccessibleName(QStringLiteral("固定通道名单"));
    m_pins->setColumnCount(2);m_pins->setHeaderLabels({QStringLiteral("通道"),QStringLiteral("相对槽")});
    m_pins->setHeaderHidden(true);m_pins->setRootIsDecorated(false);m_pins->setItemsExpandable(false);
    m_pins->setUniformRowHeights(true);m_pins->setFrameShape(QFrame::NoFrame);
    m_pins->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_pins->header()->setStretchLastSection(false);
    m_pins->header()->setSectionResizeMode(0,QHeaderView::Stretch);
    m_pins->header()->setSectionResizeMode(1,QHeaderView::ResizeToContents);
    layout->addWidget(m_pins);layout->addStretch();
    auto focusPin=[this](QTreeWidgetItem *item){
        auto ch=itemChannel(item);
        if(!ch.valid())return;
        const auto *tdm=m_hub->tdmContext();
        if(tdm->enabled() && ch.slot<0)ch.slot=tdmLocalElePair(tdm->pair02()).first;
        if((ch.slot>=0)==tdm->enabled() && !(m_group->focusedChannel()==ch))
            m_group->focus(ch,tdm->enabled());
    };
    connect(m_pins,&QTreeWidget::currentItemChanged,this,[focusPin](QTreeWidgetItem *item,QTreeWidgetItem*){focusPin(item);});
    connect(m_pins,&QTreeWidget::itemActivated,this,[focusPin](QTreeWidgetItem *item,int){focusPin(item);});
    auto *unpin=new QAction(QStringLiteral("取消固定"),m_pins);
    unpin->setShortcut(QKeySequence::Delete);unpin->setShortcutContext(Qt::WidgetShortcut);
    m_pins->addAction(unpin);
    connect(unpin,&QAction::triggered,this,[this](){
        const auto ch=itemChannel(m_pins->currentItem());
        auto pins=m_group->channels();if(ch.valid() && pins.removeOne(ch))m_group->setChannels(pins);
    });


    auto showValue=[this,value,group](){
        const auto reading=m_map->valueText(group->focusedChannel());
        value->setText(reading.isEmpty()?QStringLiteral("—"):reading);
    };
    connect(metric,&QComboBox::currentIndexChanged,m_map,&ActivityMapView::setMetricMode);
    connect(m_map,&ActivityMapView::lanePicked,this,[group](int adc,int slot){
        group->focus({adc,slot},slot>=0);
    });
    connect(metric,&QComboBox::currentIndexChanged,this,showValue);
    auto update = [=](){
        const auto ch=group->focusedChannel();
        const bool valid=ch.valid() && ((ch.slot>=0)==hub->tdmContext()->enabled());
        const bool fixed=valid && group->channels().contains(ch);
        focus->setText(valid ? channelDisplayName(ch) : QStringLiteral("未选通道"));
        pin->setEnabled(valid);pin->setChecked(fixed);
        pin->setToolTip(fixed ? QStringLiteral("取消固定") : QStringLiteral("固定当前通道"));
        pin->setAccessibleName(pin->toolTip());
        list->setText(QStringLiteral("已固定 %1").arg(group->channels().size()));
        list->setEnabled(!group->channels().isEmpty());
        popout->setEnabled(!group->channels().isEmpty());
        syncPinFocus();
        m_map->setHighlights(group->channels(),valid?ch:ObservationChannel{});
        showValue();
    };
    connect(pin,&QPushButton::clicked,this,[group](){
        auto pins=group->channels();const auto ch=group->focusedChannel();
        if (!pins.removeOne(ch)) pins.append(ch);
        group->setChannels(pins);
    });
    connect(popout,&QToolButton::clicked,this,&ChannelBar::openObservation);
    connect(menu,&QMenu::aboutToShow,this,[menu,group](){
        menu->clear();
        for(const auto &ch:group->channels()) {
            auto *action=menu->addAction(channelDisplayName(ch));
            action->setCheckable(true);action->setChecked(true);
            QObject::connect(action,&QAction::triggered,group,[group,ch](){
                auto pins=group->channels();pins.removeAll(ch);group->setChannels(pins);
            });
        }
        menu->addSeparator();
        menu->addAction(QStringLiteral("清空固定名单"),group,[group](){group->setChannels({});});
    });
    connect(group,&ObservationGroup::changed,this,[this,update](){rebuildPinList();update();});
    connect(group,&ObservationGroup::focused,this,update);
    auto syncMode=[=](bool enabled,bool pair02){
        direct->setChecked(!enabled);tdm->setChecked(enabled);
        m_map->setTdmDisplay(enabled,pair02);
        mode->setText(enabled?QStringLiteral("256 ADC × 4 槽"):QStringLiteral("16 × 16 · ADC 0–255"));
        slotKey->setVisible(enabled);
        slotKey->setText(QStringLiteral("单格：上 R0 │ R1  ·  下 R2 │ R3"));
        rebuildPinList();update();
    };
    auto request=[=](bool enabled){
        const auto *context=hub->tdmContext();
        direct->setChecked(!context->enabled());tdm->setChecked(context->enabled());
        hub->tdmContext()->requestMode(enabled);
    };
    connect(direct,&QPushButton::clicked,this,[request](){request(false);});
    connect(tdm,&QPushButton::clicked,this,[request](){request(true);});
    connect(hub->tdmContext(),&TdmContext::changed,this,syncMode);
    syncMode(hub->tdmContext()->enabled(),hub->tdmContext()->pair02());
    m_state->timelineEpoch=hub->timelineEpoch();
    auto syncRate=[this](){QMutexLocker lock(&m_state->lock);m_state->metricWindowFrames=qMax(64,int(std::lround(m_hub->sampleRate()*.1)));};
    connect(hub,&SessionHub::stateChanged,this,syncRate);
    connect(hub,&SessionHub::timelineReset,this,[this,showValue](quint64 epoch,qint64){
        QMutexLocker lock(&m_state->lock);
        m_state->timelineEpoch=epoch;m_state->metrics.clear();m_state->tdmMetrics.clear();
        m_seen=m_state->metricsEpoch;lock.unlock();m_map->clearMetrics();showValue();
    });
    m_refresh.setInterval(100);
    connect(&m_refresh,&QTimer::timeout,this,[this,showValue](){
        QMutexLocker lock(&m_state->lock);
        if(m_seen==m_state->metricsEpoch) return;
        m_seen=m_state->metricsEpoch;
        auto adc=m_state->metrics,tdm=m_state->tdmMetrics;
        lock.unlock();
        m_map->setMetrics(adc);m_map->setTdmMetrics(tdm);showValue();
    });
}

void ChannelBar::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (!m_sorter) {
        m_stop.store(false);
        const auto origin=m_hub->addSubscriberWithFrameOrigin(m_queue);
        m_sorter=new DataSorter(m_queue,m_state,&m_stop,m_hub->timelineEpochCounter(),m_hub->referenceModeCounter(),
                                m_hub->timelineFrameOriginCounter(),origin,this);
        m_sorter->start();
    }
    m_seen=0;
    m_refresh.start();
}
void ChannelBar::hideEvent(QHideEvent *event) {
    unsubscribeMetrics();
    QWidget::hideEvent(event);
}

ChannelBar::~ChannelBar(){
    unsubscribeMetrics();
}
void ChannelBar::unsubscribeMetrics(){
    m_refresh.stop();
    if (!m_sorter) return;
    m_stop.store(true);
    m_hub->removeSubscriber(m_queue);
    m_queue->wakeAll();m_sorter->wait();
    delete m_sorter;m_sorter=nullptr;
}
void ChannelBar::rebuildPinList(){
    const QSignalBlocker guard(m_pins);
    const int scroll=m_pins->verticalScrollBar()->value();
    const bool tdm=m_hub->tdmContext()->enabled();
    m_pins->clear();
    for(const auto &ch:m_group->channels()){
        const auto pair=tdmLocalElePair(m_hub->tdmContext()->pair02());
        const bool wholePair=tdm && ch.slot<0;
        const QString slot=ch.slot>=0?QStringLiteral("R%1").arg(ch.slot):wholePair?
            QStringLiteral("R%1 / R%2").arg(pair.first).arg(pair.second):QString();
        auto *item=new QTreeWidgetItem(m_pins,{QStringLiteral("ADC %1").arg(ch.adc),slot});
        item->setData(0,Qt::UserRole,ch.adc);item->setData(1,Qt::UserRole,ch.slot);
        QPixmap pm(12,8);pm.fill(Qt::transparent);
        {
            QPainter ink(&pm);
            auto stroke=[&](ObservationChannel c,int y){ink.setPen(QPen(channelSignalColor(c,m_plotBackground),2));ink.drawLine(1,y,11,y);};
            if(wholePair){stroke({ch.adc,pair.first},2);stroke({ch.adc,pair.second},6);}
            else stroke(ch,4);
        }
        item->setIcon(0,QIcon(pm));
        item->setToolTip(0,wholePair?channelDisplayName(ch)+QStringLiteral(" · 整路固定"):channelDisplayName(ch));item->setDisabled(!tdm && ch.slot>=0);
    }
    const int count=m_pins->topLevelItemCount();
    m_pins->setVisible(count>0);
    m_pins->setFixedHeight(qMin(5,count)*qMax(26,m_pins->sizeHintForRow(0))+2);
    syncPinFocus();
    m_pins->verticalScrollBar()->setValue(scroll);
}

void ChannelBar::syncPinFocus(){
    const QSignalBlocker guard(m_pins);
    const auto f=m_group->focusedChannel();
    QTreeWidgetItem *selected=nullptr;
    for(int i=0;i<m_pins->topLevelItemCount();++i){
        auto *item=m_pins->topLevelItem(i);
        const auto ch=itemChannel(item);
        if(item->isDisabled() || !f.valid() || (f.slot>=0)!=m_hub->tdmContext()->enabled())continue;
        if(ch==f){selected=item;break;}
        if(ch.slot<0 && ch.adc==f.adc)selected=item;
    }
    if(m_pins->currentItem()!=selected){
        m_pins->setCurrentItem(selected);
        if(!selected)m_pins->clearSelection();
    }
}

void ChannelBar::setModeControlState(const QString &status,const QString &tip,bool enabled,bool fileMode){
    m_modeStatus->setText(status);
    m_modeStatus->setToolTip(tip);
    m_directMode->setEnabled(enabled);m_tdmMode->setEnabled(enabled);
    m_directMode->setText(fileMode?QStringLiteral("直采解读"):QStringLiteral("设为直采"));
    m_tdmMode->setText(fileMode?QStringLiteral("TDM 解读"):QStringLiteral("设为 TDM"));
    m_directMode->setToolTip(tip);m_tdmMode->setToolTip(tip);
}

void ChannelBar::setTheme(const ThemePalette &p){
    m_map->setPalette(p);m_plotBackground=p.plotBg;rebuildPinList();
}
}

