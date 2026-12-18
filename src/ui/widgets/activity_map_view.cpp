#include "activity_map_view.h"

#include <QFontMetrics>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QToolTip>
#include <QLinearGradient>
#include <QPainter>

#include "core/channel_routing.h"
#include "ui/activity_ramp.h"

#include <cmath>
#include "src/core/channel_info.h"
#include "ui/channel_presentation.h"

namespace ccv2 {

void ActivityMapView::clearMetrics()
{
    m_states.fill(ChannelState{}, kChannelsTotal);
    m_tdmStates.fill(ChannelState{}, kGlobalChannels * kTdmPhaseCount);
    m_maxRms = 1.0;
    m_maxP2p = 1.0;
    m_tdmMaxRms = 1.0;
    m_tdmMaxP2p = 1.0;
    update();
}

namespace {

constexpr int kGridSide = 16;
static_assert(kGridSide*kGridSide == kChannelsTotal);

} // namespace

ActivityMapView::ActivityMapView(QWidget *parent)
    : QWidget(parent)
    , m_states(kGlobalChannels)
    , m_tdmStates(kGlobalChannels * kTdmPhaseCount)
{
    setMinimumWidth(160);
    setFixedHeight(298);
    setAccessibleName(QStringLiteral("通道活动图"));
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
}

void ActivityMapView::setPalette(const ThemePalette &palette)
{
    m_palette = palette;
    update();
}

void ActivityMapView::setPaletteColors(const QMap<QString, QString> &palette)
{
    for (auto it = palette.cbegin(); it != palette.cend(); ++it) {
        m_paletteColors[it.key()] = it.value();
    }
    update();
}

void ActivityMapView::setHighlights(const QVector<ObservationChannel> &pins, ObservationChannel focus)
{
    m_pinnedAdcs.clear();
    m_pinnedSlots.clear();
    for (const auto &ch : pins) {
        if (!ch.valid()) continue;
        if (ch.slot<0) m_pinnedAdcs.insert(ch.adc);
        else m_pinnedSlots.insert(ch.relativeId());
    }
    m_focus=focus;
    update();
}

void ActivityMapView::setMetricMode(int mode)
{
    m_metricMode = qBound(static_cast<int>(MetricRms), mode, static_cast<int>(MetricSaturation));
    update();
}

void ActivityMapView::setTdmDisplay(bool enabled, bool pair02)
{
    if (m_tdmDisplay == enabled && m_pair02 == pair02) {
        return;
    }
    m_tdmDisplay = enabled;
    m_pair02 = pair02;
    update();
}



bool ActivityMapView::isPinned(ObservationChannel lane) const
{
    if (lane.slot < 0) return m_pinnedAdcs.contains(lane.adc);
    const auto pair = tdmLocalElePair(m_pair02);
    return m_pinnedSlots.contains(lane.relativeId()) ||
           (m_pinnedAdcs.contains(lane.adc) && (lane.slot == pair.first || lane.slot == pair.second));
}

const ActivityMapView::ChannelState &ActivityMapView::stateFor(ObservationChannel lane) const
{
    return lane.slot < 0 ? m_states[lane.adc] : m_tdmStates[lane.relativeId()];
}

QColor ActivityMapView::emptyTileColor() const
{
    const auto bg = colorFromPalette("plotBg",QColor("#101418"));
    const auto fg = colorFromPalette("axis",QColor("#a0abb6"));
    const double amount = bg.lightness() > 145 ? 0.13 : 0.25;
    return QColor::fromRgbF(bg.redF()*(1-amount)+fg.redF()*amount,
                            bg.greenF()*(1-amount)+fg.greenF()*amount,
                            bg.blueF()*(1-amount)+fg.blueF()*amount);
}

double ActivityMapView::maxRms() const
{
    return m_maxRms;
}

void ActivityMapView::onChannelMetrics(int globalChannel, double rms, double p2p, bool saturated, bool packetLoss)
{
    if (globalChannel < 0 || globalChannel >= kGlobalChannels) {
        return;
    }
    m_states[globalChannel].rms = rms;
    m_states[globalChannel].p2p = p2p;
    m_states[globalChannel].saturated = saturated;
    m_states[globalChannel].packetLoss = packetLoss;
    m_states[globalChannel].displaySkipped = false;
    m_states[globalChannel].valid = true;
    if (rms > m_maxRms) {
        m_maxRms = rms;
    }
    update();
}

void ActivityMapView::setMetrics(const QVector<RealtimeChannelMetric> &metrics)
{
    const int n = qMin(metrics.size(), m_states.size());
    double currentMax = 1e-9;
    double currentMaxP2p = 1e-9;
    for (int ch = 0; ch < n; ++ch) {
        m_states[ch].mean = metrics[ch].mean;
        m_states[ch].rms = metrics[ch].rms;
        m_states[ch].p2p = metrics[ch].p2p;
        m_states[ch].saturated = metrics[ch].saturated;
        m_states[ch].packetLoss = metrics[ch].packetLoss;
        m_states[ch].displaySkipped = metrics[ch].displaySkipped;
        m_states[ch].valid = metrics[ch].valid;
        if (metrics[ch].valid) {
            currentMax = qMax(currentMax, metrics[ch].rms);
            currentMaxP2p = qMax(currentMaxP2p, metrics[ch].p2p);
        }
    }
    m_maxRms = currentMax;
    m_maxP2p = currentMaxP2p;
    update();
}

void ActivityMapView::setTdmMetrics(const QVector<RealtimeChannelMetric> &metrics)
{
    const int n = qMin(metrics.size(), m_tdmStates.size());
    double currentMax = 1e-9;
    double currentMaxP2p = 1e-9;
    for (int idx = 0; idx < n; ++idx) {
        m_tdmStates[idx].mean = metrics[idx].mean;
        m_tdmStates[idx].rms = metrics[idx].rms;
        m_tdmStates[idx].p2p = metrics[idx].p2p;
        m_tdmStates[idx].saturated = metrics[idx].saturated;
        m_tdmStates[idx].packetLoss = metrics[idx].packetLoss;
        m_tdmStates[idx].displaySkipped = metrics[idx].displaySkipped;
        m_tdmStates[idx].valid = metrics[idx].valid;
        if (metrics[idx].valid) {
            currentMax = qMax(currentMax, metrics[idx].rms);
            currentMaxP2p = qMax(currentMaxP2p, metrics[idx].p2p);
        }
    }
    m_tdmMaxRms = currentMax;
    m_tdmMaxP2p = currentMaxP2p;
    update();
}

QColor ActivityMapView::colorFromPalette(const QString &key, const QColor &fallback) const
{
    const QColor fromMap(m_paletteColors.value(key));
    if (fromMap.isValid()) {
        return fromMap;
    }
    if (key == QStringLiteral("plotBg") && m_palette.plotBg.isValid()) {
        return m_palette.plotBg;
    }
    if (key == QStringLiteral("border") && m_palette.cardBorder.isValid()) {
        return m_palette.cardBorder;
    }
    if (key == QStringLiteral("axis") && m_palette.plotAxis.isValid()) {
        return m_palette.plotAxis;
    }
    if (key == QStringLiteral("primary") && m_palette.primary.isValid()) {
        return m_palette.primary;
    }
    if (key == QStringLiteral("warning") && m_palette.warning.isValid()) {
        return m_palette.warning;
    }
    if (key == QStringLiteral("error") && m_palette.error.isValid()) {
        return m_palette.error;
    }
    return fallback;
}

QColor ActivityMapView::activityColor(double intensity) const
{
    return activityRampColor(intensity);
}

double ActivityMapView::metricValue(const ChannelState &state) const
{
    if (m_metricMode == MetricP2p) {
        return state.p2p;
    }
    if (m_metricMode == MetricMean) {
        return state.mean;
    }
    if (m_metricMode == MetricSaturation) {
        return state.saturated ? 1.0 : 0.0;
    }
    return state.rms;
}

double ActivityMapView::metricMax() const
{
    if (m_metricMode == MetricP2p) {
        return m_tdmDisplay ? m_tdmMaxP2p : m_maxP2p;
    }
    if (m_metricMode == MetricMean) {
        return 1.8;
    }
    if (m_metricMode == MetricSaturation) {
        return 1.0;
    }
    return m_tdmDisplay ? m_tdmMaxRms : m_maxRms;
}

QString ActivityMapView::metricName() const
{
    if (m_metricMode == MetricP2p) {
        return QStringLiteral("峰峰值");
    }
    if (m_metricMode == MetricMean) {
        return QStringLiteral("均值");
    }
    if (m_metricMode == MetricSaturation) {
        return QStringLiteral("饱和");
    }
    return QStringLiteral("AC RMS");
}

QString ActivityMapView::metricScaleText() const
{
    if (m_metricMode == MetricSaturation) {
        return QStringLiteral("饱和状态");
    }
    if (m_metricMode == MetricMean) {
        return QStringLiteral("0 V .. 1.8 V");
    }
    return QStringLiteral("0 .. %1").arg(voltageText(metricMax()));
}

QColor ActivityMapView::colorForState(const ChannelState &state,
                                      const QColor &warning,
                                      const QColor &error) const
{
    if (!state.valid) {
        return emptyTileColor();
    }
    if (state.packetLoss) {
        return error;
    }
    if (state.saturated) {
        return warning;
    }

    double normalized = 0.0;
    if (m_metricMode == MetricMean) {
        normalized = qBound(0.0, state.mean / 1.8, 1.0);
    } else if (m_metricMode == MetricSaturation) {
        normalized = state.saturated ? 1.0 : 0.0;
    } else {
        const double maxValue = metricMax();
        normalized = maxValue > 1e-12 ? metricValue(state) / maxValue : 0.0;
    }
    const double intensity = (m_metricMode == MetricMean || m_metricMode == MetricSaturation)
                                 ? normalized
                                 : std::log1p(8.0 * normalized) / std::log(9.0);
    return activityColor(intensity);
}

QString ActivityMapView::valueText(ObservationChannel lane) const
{
    if (!lane.valid() || m_tdmDisplay!=(lane.slot>=0)) return {};
    const auto &state = stateFor(lane);
    if (!state.valid) return QStringLiteral("等待数据");
    if (state.packetLoss) return QStringLiteral("缺帧");
    const QString suffix=state.displaySkipped?QStringLiteral(" · 显示跳帧"):QString();
    if (m_metricMode==MetricSaturation) return (state.saturated ? QStringLiteral("饱和") : QStringLiteral("未饱和"))+suffix;
    return voltageText(metricValue(state)) + (state.saturated ? QStringLiteral(" · 饱和") : QString())+suffix;
}

QRectF ActivityMapView::mapRect() const
{
    const double side=qMax(16.0,qMin(256.0,qMin(width()-30.0,height()-42.0)));
    return QRectF(std::floor((width()-side+22.0)/2),17,side,side);
}

ObservationChannel ActivityMapView::laneAt(const QPointF &point) const
{
    const QRectF grid=mapRect();
    if (!grid.contains(point) || point.x()>=grid.right() || point.y()>=grid.bottom()) return {};
    const double x = (point.x()-grid.left())*kGridSide/grid.width();
    const double y = (point.y()-grid.top())*kGridSide/grid.height();
    const int col = qBound(0,int(x),kGridSide-1);
    const int row = qBound(0,int(y),kGridSide-1);
    const int slot=m_tdmDisplay?2*int(y-row>=.5)+int(x-col>=.5):-1;
    return {row*kGridSide+col,slot};
}

bool ActivityMapView::event(QEvent *e)
{
    if(e->type()==QEvent::ToolTip) {
        auto *help=static_cast<QHelpEvent*>(e);
        const auto lane=laneAt(help->pos());
        if(lane.valid()) {
            const QString name=channelDisplayName(lane);
            QToolTip::showText(help->globalPos(),name+"\n"+metricName()+": "+valueText(lane),this);
        } else QToolTip::hideText();
        return true;
    }
    return QWidget::event(e);
}

void ActivityMapView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const QRectF grid=mapRect();
    const double cell=grid.width()/kGridSide;
    const auto bg=colorFromPalette("plotBg",QColor("#101418"));
    const auto axis=colorFromPalette("axis",QColor("#a0abb6"));
    const auto pin=colorFromPalette("primary",QColor("#7aa7ff"));
    const auto warning=colorFromPalette("warning",QColor("#e8b86d"));
    const auto error=colorFromPalette("error",QColor("#ff7b72"));
    p.fillRect(rect(),bg);
    QFont font=p.font();font.setPixelSize(10);p.setFont(font);
    p.setPen(axis);
    for(int i=0;i<kGridSide;++i) {
        p.drawText(QRectF(grid.left()+i*cell,0,cell,15),Qt::AlignCenter,QString::number(i));
        p.drawText(QRectF(grid.left()-27,grid.top()+i*cell,24,cell),Qt::AlignRight|Qt::AlignVCenter,QString::number(i*kGridSide));
    }
    QFont tileFont(QStringLiteral("Consolas"));
    tileFont.setPixelSize(8);
    const bool showNumbers=!m_tdmDisplay && QFontMetrics(tileFont).horizontalAdvance("255")<=cell-2;
    const double half=cell*.5;
    const QColor edge=colorFromPalette("border",QColor("#34404a"));
    const QColor empty=emptyTileColor();
    bool anyData=false;
    for(int adc=0;adc<kChannelsTotal;++adc) {
        const QPointF origin(grid.left()+(adc%kGridSide)*cell,grid.top()+(adc/kGridSide)*cell);
        const QRectF adcCard(origin.x()+1,origin.y()+1,cell-2,cell-2);
        if(m_tdmDisplay)p.fillRect(adcCard,edge);
        for(int i=0;i<(m_tdmDisplay?kTdmPhaseCount:1);++i) {
            const ObservationChannel lane{adc,m_tdmDisplay?i:-1};
            QRectF tile=adcCard;
            if(m_tdmDisplay){
                // More separation between ADCs than between sibling slots.
                const double xSplit=origin.x()+half,ySplit=origin.y()+half;
                tile.setLeft(i%2?xSplit+.4:adcCard.left()+.5);
                tile.setRight(i%2?adcCard.right()-.5:xSplit-.4);
                tile.setTop(i/2?ySplit+.4:adcCard.top()+.5);
                tile.setBottom(i/2?adcCard.bottom()-.5:ySplit-.4);
            }
            const auto &state=stateFor(lane);
            const QColor fill=state.valid?colorForState(state,warning,error):empty;
            anyData=anyData || state.valid;
            p.fillRect(tile,fill);
            if(showNumbers) {
                p.setFont(tileFont);
                p.setPen(fill.lightness()>145?QColor("#14181b"):QColor("#e1e6ec"));
                p.drawText(tile,Qt::AlignCenter,QString::number(adc));
            }
            if(isPinned(lane)) {
                p.setPen(QPen(pin,1));
                p.setBrush(Qt::NoBrush);
                p.drawRect(tile.adjusted(.5,.5,-.5,-.5));
            }
            if(lane==m_focus) {
                const auto mark=tile.adjusted(.5,.5,-.5,-.5);
                const double arm=qMax(1.,qMin(3.,mark.height()/2));
                p.setPen(QPen(fill.lightness()>145?Qt::black:Qt::white,1));
                p.drawLine(mark.topLeft(),mark.topLeft()+QPointF(arm,0));
                p.drawLine(mark.topLeft(),mark.topLeft()+QPointF(0,arm));
                p.drawLine(mark.bottomRight(),mark.bottomRight()-QPointF(arm,0));
                p.drawLine(mark.bottomRight(),mark.bottomRight()-QPointF(0,arm));
            }
        }
    }
    p.setFont(font);
    QColor guide=axis;guide.setAlpha(82);
    p.setPen(guide);
    for(int i=4;i<kGridSide;i+=4){
        const double x=grid.left()+i*cell, y=grid.top()+i*cell;
        p.drawLine(QPointF(x,grid.top()),QPointF(x,grid.bottom()-1));
        p.drawLine(QPointF(grid.left(),y),QPointF(grid.right()-1,y));
    }
    const QRectF legend(grid.left(),grid.bottom()+5,grid.width(),16);
    double x=legend.left();
    auto swatch=[&](QColor color,const QString &label) {
        p.fillRect(QRectF(x,legend.top()+5,7,7),color);
        x+=10;
        const double w=p.fontMetrics().horizontalAdvance(label)+2;
        p.setPen(axis);
        p.drawText(QRectF(x,legend.top(),w,legend.height()),Qt::AlignVCenter|Qt::AlignLeft,label);
        x+=w+6;
    };
    if(!anyData) {
        swatch(empty,QStringLiteral("等待数据"));
        return;
    }
    if(m_metricMode!=MetricSaturation) {
        QRectF ramp(x,legend.top()+5,34,7);
        QLinearGradient gradient(ramp.topLeft(),ramp.topRight());
        gradient.setColorAt(0,activityColor(0));gradient.setColorAt(.5,activityColor(.5));gradient.setColorAt(1,activityColor(1));
        p.fillRect(ramp,gradient);x=ramp.right()+5;
        const QString scale=metricScaleText();
        const double w=p.fontMetrics().horizontalAdvance(scale)+2;
        p.setPen(axis);p.drawText(QRectF(x,legend.top(),w,legend.height()),Qt::AlignVCenter|Qt::AlignLeft,scale);x+=w+8;
    } else swatch(activityColor(0),QStringLiteral("正常"));
    swatch(warning,QStringLiteral("饱和"));
    swatch(error,QStringLiteral("缺帧"));
}

void ActivityMapView::mousePressEvent(QMouseEvent *event)
{
    const auto lane=laneAt(event->position());
    if (lane.valid() && event->button()==Qt::LeftButton) {
        emit lanePicked(lane.adc,lane.slot);
        emit channelClicked(lane.adc);
    }
}

} // namespace ccv2
