#include "ui/widgets/spike_grid_view.h"

#include <algorithm>
#include <cmath>

#include <QMouseEvent>
#include <QHelpEvent>
#include <QToolTip>
#include <QPainter>
#include <QPaintEvent>
#include <QResizeEvent>

#include "signal/spike_snippet_store.h"
#include "ui/spike_page_layout.h"
#include "ui/channel_presentation.h"

namespace ccv2 {

namespace {
constexpr int kMinCellW = 26;
constexpr int kMinCellH = 20;
// Labels/rates are unreadable below this cell size; the grid then shows
// waveforms only (still the point of the panel at 512 electrodes).
constexpr int kLabelMinW = 44;
constexpr int kLabelMinH = 30;
constexpr int kDetailAxisLeft = 82;
}  // namespace

SpikeGridView::SpikeGridView(QWidget *parent) : QWidget(parent) {
    setMinimumSize(480, 320);
    setAutoFillBackground(false);
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setMouseTracking(true);
}

void SpikeGridView::setStore(SpikeSnippetStore *store) {
    m_store = store;
    m_fadeStepsLeft=0;
    const int lanes = store ? store->channels() : 0;
    m_seen.fill(0, lanes);
    m_autoScaleV.fill(0.0, lanes);
    if (m_labels.size() != lanes) {
        m_labels.resize(lanes);
        for (int i = 0; i < lanes; ++i) m_labels[i] = i;
    }
    m_layersValid = false;
    recalcGeometry();
    update();
}

void SpikeGridView::setArrayLayout(const QVector<int> &labels,const QVector<int> &lanes,bool fixedAdcGrid,int adcPage,int phaseOffset) {
    if (m_filterLanes && lanes==m_visibleLanes && labels==m_labels && fixedAdcGrid==m_fixedAdcGrid &&
        adcPage==m_adcPage && phaseOffset==m_phaseOffset) return;
    m_adcPage=adcPage;m_phaseOffset=phaseOffset;
    m_filterLanes=true;
    m_labels=labels;
    m_fixedAdcGrid=fixedAdcGrid;
    m_visibleLanes=lanes;
    m_hoverLane=-1;
    m_contiguousLanes=true;
    for(int i=1;i<lanes.size();++i) if(lanes[i]!=lanes[i-1]+1){m_contiguousLanes=false;break;}
    m_displayIndex.fill(-1,lanes.isEmpty()?0:1+*std::max_element(lanes.cbegin(),lanes.cend()));
    m_cellLanes.fill(-1,fixedAdcGrid?256:lanes.size());
    for(int i=0;i<lanes.size();++i){
        const int lane=lanes[i];
        int pos=fixedAdcGrid?labels.value(lane,-1):i;
        if(adcPage>=0) {
            const auto channel=sourceChannelForLane(lane,true,phaseOffset);
            pos=(channel.adc-spikepage::firstAdc(adcPage))*4+channel.slot;
        }
        if(lane>=0 && pos>=0 && pos<m_cellLanes.size()){
            m_displayIndex[lane]=pos;m_cellLanes[pos]=lane;
        }
    }
    rebuildAll();
}

void SpikeGridView::setColumns(int columns) {
    if (m_columns == columns) return;
    m_columns = columns;
    m_layersValid = false;
    recalcGeometry();
    rebuildAll();
}

void SpikeGridView::setYFullScaleMicrovolts(double uv) {
    const double v = qMax(1e-6, uv * 1e-6);
    if (qFuzzyCompare(v, m_yFullScaleV)) return;
    m_yFullScaleV = v;
    rebuildAll();
}

void SpikeGridView::setAutoScale(bool on) {
    if (m_autoScale == on) return;
    m_autoScale = on;
    rebuildAll();
}

void SpikeGridView::setFadeEnabled(bool on) { m_fade = on; }

void SpikeGridView::setSnippetDrawLimits(int incrementalPerLane, int rebuildPerLane) {
    const int incremental = qMax(1, incrementalPerLane);
    const int rebuild = qMax(1, rebuildPerLane);
    if (m_incrementalDrawLimit == incremental &&
        m_rebuildDrawLimit == rebuild) {
        return;
    }
    m_incrementalDrawLimit = incremental;
    m_rebuildDrawLimit = rebuild;
    rebuildAll();
}

void SpikeGridView::setFocusLane(int lane) {
    if (m_focusLane == lane) return;
    m_focusLane = lane;
    setCursor(m_thresholdEditingEnabled && lane >= 0 ? Qt::SizeVerCursor
                                                     : Qt::ArrowCursor);
    m_layersValid = false;
    rebuildAll();
}

void SpikeGridView::setTimebase(double sampleRate, int preSamples) {
    const double rate = qMax(1.0, sampleRate);
    const int pre = qMax(0, preSamples);
    if (qFuzzyCompare(rate, m_sampleRate) && pre == m_preSamples) return;
    m_sampleRate = rate;
    m_preSamples = pre;
    if (m_layersValid && m_focusLane >= 0) rebuildBackground();
    update();
}

void SpikeGridView::setSelectedLane(int lane) {
    if (m_selected == lane) return;
    m_selected = lane;
    update();
}

void SpikeGridView::setPlaceholderText(const QString &text) {
    m_placeholder = text;
    update();
}

void SpikeGridView::setRates(const QVector<double> &ratesHz) {
    if (m_rates==ratesHz) return;
    m_rates = ratesHz;
    update();
}

void SpikeGridView::setThresholds(const QVector<double> &thresholdsV) {
    if (m_thresholds==thresholdsV) return;
    m_thresholds = thresholdsV;
    update();
}

void SpikeGridView::setThresholdEditingEnabled(bool enabled) {
    m_thresholdEditingEnabled = enabled;
    if (!enabled) m_draggingThreshold = false;
    setCursor(enabled && m_focusLane >= 0 ? Qt::SizeVerCursor : Qt::ArrowCursor);
}

void SpikeGridView::setThemePalette(const QMap<QString, QString> &palette) {
    auto pick = [&](const QString &key, QColor &dst) {
        const QString value = palette.value(key).trimmed();
        if (!value.isEmpty()) {
            const QColor c(value);
            if (c.isValid()) dst = c;
        }
    };
    pick(QStringLiteral("plotBg"), m_plotBg);
    pick(QStringLiteral("grid"), m_grid);
    pick(QStringLiteral("axis"), m_axis);
    pick(QStringLiteral("wave"), m_wave);
    pick(QStringLiteral("border"), m_border);
    m_layersValid = false;
    update();
}

void SpikeGridView::recalcGeometry() {
    const int lanes = m_filterLanes ? m_visibleLanes.size() : m_store ? m_store->channels() : 0;
    if (lanes <= 0) {
        m_effColumns = 1;
        m_rows = 1;
        m_cellW = m_cellH = 0;
        return;
    }
    if (m_focusLane >= -1) {
        // Detail mode: leave room for the axes around one big cell.
        m_effColumns = 1;
        m_rows = 1;
        m_cellW = qMax(1, width() - (m_compactAxes ? 58 : kDetailAxisLeft) - 8);
        m_cellH = qMax(1, height() - 6 - 18);
        return;
    }
    m_marginL=!m_fixedAdcGrid && lanes>=128?32:4;
    m_marginT=!m_fixedAdcGrid && lanes>=128 && m_contiguousLanes?20:4;
    const int availW = qMax(1, width() - m_marginL - m_marginR);
    const int availH = qMax(1, height() - m_marginT - m_marginB);

    if(m_fixedAdcGrid){
        m_effColumns=16;m_rows=16;m_cellW=availW/16;m_cellH=availH/16;
        return;
    } else if (m_columns > 0) {
        const int minCols=(lanes+qMax(1,availH/6)-1)/qMax(1,availH/6);
        m_effColumns = qBound(minCols, m_columns, lanes);
    } else {
        // Pick the column count whose cells come closest to a 4:3 shape.
        int best = 1;
        double bestScore = 1e18;
        for (int cols = 1; cols <= lanes; ++cols) {
            const int rows = (lanes + cols - 1) / cols;
            const double cw = static_cast<double>(availW) / cols;
            const double chh = static_cast<double>(availH) / rows;
            if (cw < kMinCellW || chh < kMinCellH) continue;
            const double score = std::abs(cw / qMax(1.0, chh) - 1.35);
            if (score < bestScore) {
                bestScore = score;
                best = cols;
            }
        }
        if (bestScore > 1e17) {
            // Nothing fits the minimum cell size; fall back to near-square.
            best = qMax(1, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(lanes)))));
        }
        m_effColumns = best;
    }
    m_rows = (lanes + m_effColumns - 1) / m_effColumns;
    m_cellW = availW / m_effColumns;
    m_cellH = availH / qMax(1, m_rows);
}

QRect SpikeGridView::groupBox(int group) const {
    return QRect(m_marginL+(group%spikepage::across)*2*m_cellW,
                 m_marginT+(group/spikepage::across)*2*m_cellH,2*m_cellW-3,2*m_cellH-3);
}

QRect SpikeGridView::groupSlot(int group,int slot) const {
    const auto box=groupBox(group);
    const auto area=box.adjusted(1,qBound(12,box.height()/4,19),-1,-1);
    const int x=slot%2,y=slot/2;
    return QRect(area.left()+area.width()*x/2,area.top()+area.height()*y/2,
        area.width()*(x+1)/2-area.width()*x/2,area.height()*(y+1)/2-area.height()*y/2);
}

SpikeGridView::CellRect SpikeGridView::cellRect(int lane) const {
    CellRect r;
    if (m_effColumns <= 0 || m_cellW <= 0 || m_cellH <= 0) return r;
    if (m_focusLane >= -1) {
        // Only the focused lane occupies the (single) cell; every other lane
        // gets a zero-size rect so drawing/painting skips it.
        if (lane != m_focusLane) return r;
        r.x = m_compactAxes ? 58 : kDetailAxisLeft;
        r.y = 6;
        r.w = m_cellW;
        r.h = m_cellH;
        return r;
    }
    const int display=m_filterLanes ? m_displayIndex.value(lane,-1) : lane;
    if(display<0)return r;
    if(m_adcPage>=0) {
        const auto box=groupSlot(display/4,display%4);
        return {box.x(),box.y(),box.width(),box.height()};
    }
    const int col = display % m_effColumns;
    const int row = display / m_effColumns;
    r.x = m_marginL + col * m_cellW;
    r.y = m_marginT + row * m_cellH;
    r.w = m_cellW;
    r.h = m_cellH;
    return r;
}

void SpikeGridView::ensureLayers() {
    const QSize target = size() * devicePixelRatioF();
    if (m_layersValid && m_bgPixmap.size() == target) return;
    if (width() <= 0 || height() <= 0) return;

    recalcGeometry();
    m_bgPixmap = QPixmap(target);
    m_bgPixmap.setDevicePixelRatio(devicePixelRatioF());
    m_traceLayer = QPixmap(target);
    m_traceLayer.setDevicePixelRatio(devicePixelRatioF());
    m_traceLayer.fill(Qt::transparent);
    rebuildBackground();
    m_layersValid = true;
}

void SpikeGridView::rebuildBackground() {
    if (m_bgPixmap.isNull()) return;
    QPainter p(&m_bgPixmap);
    p.fillRect(rect(), m_plotBg);
    const int lanes = m_store ? m_store->channels() : 0;
    if (lanes <= 0) return;

    p.setRenderHint(QPainter::Antialiasing, false);

    if (m_focusLane >= 0) {
        const CellRect r = cellRect(m_focusLane);
        if (r.w <= 0 || r.h <= 0) return;
        QFont df = p.font();
        df.setPixelSize(m_compactAxes ? 11 : 10);
        p.setFont(df);
        p.setPen(QPen(m_border, 1));
        p.drawRect(r.x, r.y, r.w - 1, r.h - 1);

        // Amplitude gridlines at +/-50% and the zero baseline.
        const double halfUv = laneScale(m_focusLane) * 0.5e6;
        const int decimals = halfUv >= 10.0 ? 0 : halfUv >= 1.0 ? 2 : 4;
        for (double frac : {-1.0, -0.5, 0.0, 0.5, 1.0}) {
            if(m_compactAxes && std::abs(frac)==0.5)continue;
            const double y = amplitudeY(r, frac);
            p.setPen(QPen(frac == 0.0 ? m_axis : m_grid, 1,
                          frac == 0.0 ? Qt::SolidLine : Qt::DotLine));
            p.drawLine(QPointF(r.x, y), QPointF(r.x + r.w - 1, y));
            p.setPen(m_axis);
            p.drawText(QRect(0, static_cast<int>(y) - 7, r.x - 4, 14),
                       Qt::AlignRight | Qt::AlignVCenter,
                       QString::number(frac * halfUv, 'f', frac == 0.0 ? 0 : decimals)
                           + QStringLiteral("µV"));
        }
        // Time axis, zero at the threshold crossing.
        const int len = m_store->snippetLength();
        if (len <= 1) return;
        const double msPerSample = 1000.0 / m_sampleRate;
        QVector<int> ticks;
        if(m_compactAxes){ticks={0,qBound(0,m_preSamples,len-1),len-1};}
        else for(int k=0;k<len;k+=qMax(1,len/8))ticks<<k;
        for (int k : ticks) {
            const double x = r.x + 1 + static_cast<double>(k) / (len - 1) * (r.w - 3);
            p.setPen(QPen(m_grid, 1, Qt::DotLine));
            p.drawLine(QPointF(x, r.y), QPointF(x, r.y + r.h - 1));
            p.setPen(m_axis);
            p.drawText(QRect(m_compactAxes ? qBound(0,static_cast<int>(x)-22,width()-44) : static_cast<int>(x) - 22, r.y + r.h + 2, 44, 14),
                       Qt::AlignCenter,
                       QString::number((k - m_preSamples) * msPerSample, 'f', 1) + (m_compactAxes && k == len-1 ? QStringLiteral(" ms") : QString()));
        }
        p.setPen(m_axis);
        if(!m_compactAxes)p.drawText(QRect(r.x, r.y + r.h + 2, r.w - 4, 14),
                   Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("ms"));
        return;
    }

    QFont f = m_fixedAdcGrid ? QFont(QStringLiteral("Segoe UI")) : p.font();
    f.setPixelSize(m_fixedAdcGrid?qBound(9,m_cellH/2-1,13):11);
    f.setBold(m_fixedAdcGrid);
    p.setFont(f);

    if(m_marginT==20 && m_cellW>=12) {
        p.setPen(m_axis);
        for(int col=0;col<m_effColumns;++col)
            p.drawText(QRect(m_marginL+col*m_cellW,0,m_cellW,m_marginT-2),
                       Qt::AlignCenter,QString::number(col));
    }
    if(m_adcPage>=0){
        for(int i=0;i<spikepage::adcCount;++i){
            const auto box=groupBox(i);
            const QRect header(box.left(),box.top(),box.width(),groupSlot(i,0).top()-box.top());
            QColor tint=m_axis;tint.setAlpha(32);p.fillRect(header,tint);
            p.setPen(m_border);p.drawRect(box.adjusted(0,0,-1,-1));
            p.setPen(m_plotBg.lightness()<128?QColor("#e0e7ef"):QColor("#202831"));
            p.drawText(header.adjusted(3,0,-1,0),Qt::AlignLeft|Qt::AlignVCenter,
                       QStringLiteral("ADC %1").arg(spikepage::firstAdc(m_adcPage)+i));
        }
        f.setPixelSize(10);f.setBold(false);p.setFont(f);
    }
    for (int lane = 0; lane < lanes; ++lane) {
        const CellRect r = cellRect(lane);
        if (r.w <= 0 || r.h <= 0) continue;
        // One ADC heading covers the four subplots on a grouped TDM page.
        p.setPen(QPen(m_border, 1));
        p.drawRect(r.x, r.y, r.w - 1, r.h - 1);
        p.setPen(QPen(m_grid, 1, Qt::DotLine));
        const auto wave=waveArea(r);
        const int midY = wave.y + wave.h / 2;
        p.drawLine(wave.x + 1, midY, wave.x + wave.w - 2, midY);
        if(m_adcPage>=0){
            const auto c=sourceChannelForLane(lane,true,m_phaseOffset);
            p.setPen(m_axis);
            if(wave.x-r.x>=14 && r.h>=12)
                p.drawText(QRect(r.x+1,r.y,wave.x-r.x,r.h),Qt::AlignCenter,QStringLiteral("R%1").arg(c.slot));
            continue;
        }
        const int label=lane<m_labels.size()?m_labels[lane]:lane;
        if(m_marginL>4 && r.x==m_marginL && r.h>=11){
            p.setPen(m_axis);
            p.drawText(QRect(0,r.y,m_marginL-4,r.h),Qt::AlignVCenter|Qt::AlignRight,QString::number(label));
        }
        const QString number=QString::number(label);
        if(m_fixedAdcGrid) {
            const QRect header(r.x+1,r.y+1,r.w-2,wave.y-r.y-1);
            QColor tint=m_axis;tint.setAlpha(23);p.fillRect(header,tint);
            p.setPen(m_plotBg.lightness()<128 ? QColor("#e0e7ef") : QColor("#202831"));
            p.drawText(header.adjusted(3,0,-1,0),Qt::AlignLeft|Qt::AlignVCenter,number);
            continue;
        }
        if (r.h>=25 && p.fontMetrics().horizontalAdvance(number)+6<=r.w) {
            p.setPen(m_axis);
            QString text=number;
            if(m_laneName && r.w>=125 && r.h>=36)
                text=p.fontMetrics().elidedText(m_laneName(lane),Qt::ElideRight,r.w-6);
            p.drawText(r.x + 3, r.y + f.pixelSize() + 1, text);
        }
    }
}

double SpikeGridView::laneScale(int lane) const {
    if (m_autoScale && lane >= 0 && lane < m_autoScaleV.size() && m_autoScaleV[lane] > 0.0) {
        return m_autoScaleV[lane];
    }
    return m_yFullScaleV;
}

double SpikeGridView::amplitudeY(const CellRect &r, double fraction) {
    return r.y + r.h * 0.5 - fraction * ((r.h - 2) * 0.5);
}

SpikeGridView::CellRect SpikeGridView::waveArea(CellRect cell) const {
    if(m_adcPage>=0 && cell.w>0){
        const int gutter=cell.h>=12 && cell.w>=30?17:3;
        cell.x+=gutter;cell.w-=gutter;
    } else if(m_fixedAdcGrid && cell.h>0){
        const int header=qBound(0,cell.h/2,17);
        cell.y+=header;cell.h-=header;
    }
    return cell;
}

bool SpikeGridView::updateLaneScale(int lane, const QVector<float> &samples) {
    if (!m_autoScale) return false;
    const double before = laneScale(lane);
    double &span = m_autoScaleV[lane];
    for (float v : samples) {
        if (v != 0.0f && std::isfinite(v)) {
            span = qMax(span, qMax(2e-9, std::abs(double(v)) * 2.4));
        }
    }
    return before != laneScale(lane);
}

void SpikeGridView::drawSnippets(QPainter &p, int lane, const CellRect &cell,
                                const QVector<float> &flat, int count) {
    const int len = m_store->snippetLength();
    if (len <= 1 || count <= 0) return;
    const auto r=waveArea(cell);
    if(r.w<=2 || r.h<=2)return;
    const double half = laneScale(lane) * 0.5;
    const int plotX = r.x + 1;
    const int plotY = r.y + 1;
    const int plotW = r.w - 2;
    const int plotH = r.h - 2;
    const double dx = static_cast<double>(plotW - 1) / (len - 1);

    p.save();
    p.setClipRect(plotX, plotY, plotW, plotH);
    p.setRenderHint(QPainter::Antialiasing, plotW > 40);
    QColor traceColor = m_wave;
    traceColor.setAlpha(plotW > 40 ? 150 : 200);
    p.setPen(QPen(traceColor, 1.0));

    QVector<QPointF> pts(len);
    bool over=false,under=false;
    for (int s = 0; s < count; ++s) {
        const float *snip = flat.constData() + static_cast<qsizetype>(s) * len;
        for (int k = 0; k < len; ++k) {
            over |= snip[k]>half;
            under |= snip[k]<-half;
            const double y = amplitudeY(r, snip[k] / half);
            pts[k] = QPointF(plotX + k * dx,
                             qBound<double>(plotY - 2.0, y, plotY + plotH + 2.0));
        }
        p.drawPolyline(pts.constData(), len);
    }
    if (over || under) {
        p.setPen(Qt::NoPen);p.setBrush(m_threshColor);
        const double side=qMin(6.0,qMin(plotW,plotH)*.2);
        const double x=plotX+plotW-1.5*side;
        for(bool top:{true,false}) if(top?over:under) {
            const double y=top?plotY+1:plotY+plotH-2,dy=top?side:-side;
            p.drawPolygon(QPolygonF{{x,y},{x-side,y+dy},{x+side,y+dy}});
        }
    }
    m_fadeStepsLeft=128; // Limit faint rounding residue from an 8-bit alpha layer.
    p.restore();
}

void SpikeGridView::pullNewSnippets() {
    if (!m_store) return;
    if (m_focusLane == -1) return;
    ensureLayers();
    if (m_traceLayer.isNull()) return;

    const int lanes = m_store->channels();
    if (m_seen.size() != lanes) m_seen.fill(0, lanes);
    if (m_autoScaleV.size() != lanes) m_autoScaleV.fill(0.0, lanes);

    QPainter p(&m_traceLayer);
    const bool fading=m_fade && m_fadeStepsLeft>0 && (++m_fadeTick%3==0);
    if (fading) {
        // Multiply the whole layer's alpha down so older traces dim out
        // instead of accumulating into a solid block.
        p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
        p.fillRect(rect(), QColor(0, 0, 0, --m_fadeStepsLeft ? 244 : 0));
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    }

    QVector<float> flat;
    bool drewAny = false;
    bool axesChanged = false;
    const int firstLane = m_focusLane >= 0 ? m_focusLane : 0;
    const int endLane = m_focusLane >= 0 ? qMin(lanes, m_focusLane + 1) : lanes;
    for (int lane = firstLane; lane < endLane; ++lane) {
        const CellRect r = cellRect(lane);
        if (r.w <= 2 || r.h <= 2) continue;
        quint64 seq = m_seen[lane];
        int fresh =
            m_store->fetchNew(lane, &seq, &flat, m_incrementalDrawLimit);
        const bool hadTraces = m_seen[lane] > 0;
        m_seen[lane] = seq;
        if (fresh <= 0) continue;
        if (updateLaneScale(lane, flat)) {
            axesChanged |= lane == m_focusLane;
            if (hadTraces) {
                // Pixels from the old volts-to-Y mapping cannot be reused.
                p.setCompositionMode(QPainter::CompositionMode_Source);
                p.fillRect(r.x, r.y, r.w, r.h, Qt::transparent);
                p.setCompositionMode(QPainter::CompositionMode_SourceOver);
                seq = 0;
                fresh = m_store->fetchNew(lane, &seq, &flat, m_rebuildDrawLimit);
                m_seen[lane] = seq;
                updateLaneScale(lane, flat);
            }
        }
        drewAny = true;
        drawSnippets(p, lane, r, flat, fresh);
    }
    p.end();
    if (axesChanged) rebuildBackground();
    if (drewAny || fading) update();
}

void SpikeGridView::rebuildAll() {
    if (!m_store) {
        update();
        return;
    }
    const int lanes = m_store->channels();
    m_seen.fill(0, lanes);
    if (m_autoScale) m_autoScaleV.fill(0.0, lanes);
    m_layersValid = false;
    ensureLayers();
    if (m_traceLayer.isNull()) return;
    m_traceLayer.fill(Qt::transparent);

    QPainter p(&m_traceLayer);
    QVector<float> flat;
    if (m_focusLane == -1) {
        p.end();
        update();
        return;
    }
    bool axesChanged = false;
    const int firstLane = m_focusLane >= 0 ? m_focusLane : 0;
    const int endLane = m_focusLane >= 0 ? qMin(lanes, m_focusLane + 1) : lanes;
    for (int lane = firstLane; lane < endLane; ++lane) {
        const CellRect r = cellRect(lane);
        if (r.w <= 2 || r.h <= 2) continue;
        quint64 seq = 0;
        const int have =
            m_store->fetchNew(lane, &seq, &flat, m_rebuildDrawLimit);
        m_seen[lane] = seq;
        if (have > 0) {
            if (updateLaneScale(lane, flat) && lane == m_focusLane) axesChanged = true;
            drawSnippets(p, lane, r, flat, have);
        }
    }
    p.end();
    if (axesChanged) rebuildBackground();
    update();
}

void SpikeGridView::clearTraces() {
    m_fadeStepsLeft=0;
    if (m_traceLayer.isNull()) return;
    m_traceLayer.fill(Qt::transparent);
    const int lanes = m_store ? m_store->channels() : 0;
    m_seen.fill(0, lanes);
    m_autoScaleV.fill(0.0, lanes);
    if (m_layersValid && m_focusLane >= 0) rebuildBackground();
    update();
}

void SpikeGridView::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    m_layersValid = false;
    rebuildAll();
}

int SpikeGridView::laneAt(const QPoint &pos) const {
    if (!m_store || m_cellW<=0 || m_cellH<=0) return -1;
    if (m_focusLane>=-1) {
        if(m_focusLane<0 || m_focusLane>=m_store->channels())return -1;
        const auto r=cellRect(m_focusLane);
        return QRect(r.x,r.y,r.w,r.h).contains(pos)?m_focusLane:-1;
    }
    const QPoint p=pos-QPoint(m_marginL,m_marginT);
    if(p.x()<0 || p.y()<0 || p.x()>=m_cellW*m_effColumns || p.y()>=m_cellH*m_rows)return -1;
    if(m_adcPage>=0){
        const int group=(p.y()/(2*m_cellH))*spikepage::across+p.x()/(2*m_cellW);
        for(int s=0;s<4;++s)if(groupSlot(group,s).contains(pos))return m_cellLanes.value(group*4+s,-1);
        return -1;
    }
    const int display=(p.y()/m_cellH)*m_effColumns + p.x()/m_cellW;
    const int lane=m_filterLanes?m_cellLanes.value(display,-1):display;
    return lane>=0 && lane<m_store->channels()?lane:-1;
}

bool SpikeGridView::event(QEvent *event) {
    if(event->type()==QEvent::ToolTip && m_laneName) {
        auto *help=static_cast<QHelpEvent*>(event);
        const int lane=laneAt(help->pos());
        if(lane>=0)QToolTip::showText(help->globalPos(),m_laneName(lane)+
            (m_triggerCounts.isEmpty()?QString():QStringLiteral(" · 已触发 %1 次").arg(m_triggerCounts.value(lane))),this);
        else QToolTip::hideText();
        return true;
    }
    return QWidget::event(event);
}

void SpikeGridView::mousePressEvent(QMouseEvent *event) {
    if (m_thresholdEditingEnabled && m_focusLane >= 0 &&
        event->button() == Qt::LeftButton) {
        m_draggingThreshold = true;
        grabMouse();
        updateDraggedThreshold(event->pos());
        event->accept();
        return;
    }

    const int lane = laneAt(event->pos());
    if (event->button()==Qt::LeftButton && lane>=0) {
        setSelectedLane(lane);
        emit laneClicked(lane);
        event->accept();return;
    }
    QWidget::mousePressEvent(event);
}

void SpikeGridView::mouseMoveEvent(QMouseEvent *event) {
    if (m_draggingThreshold && (event->buttons() & Qt::LeftButton)) {
        updateDraggedThreshold(event->pos());
        event->accept();
        return;
    }
    if(m_focusLane < -1) {
        const int lane=laneAt(event->pos());
        if(lane!=m_hoverLane){m_hoverLane=lane;update();}
    }
    QWidget::mouseMoveEvent(event);
}

void SpikeGridView::leaveEvent(QEvent *event) {
    if(m_hoverLane>=0){m_hoverLane=-1;update();}
    QWidget::leaveEvent(event);
}

void SpikeGridView::mouseDoubleClickEvent(QMouseEvent *event){
    const int lane=laneAt(event->pos());
    if(event->button()==Qt::LeftButton && lane>=0){setSelectedLane(lane);emit laneDoubleClicked(lane);event->accept();return;}
    QWidget::mouseDoubleClickEvent(event);
}

void SpikeGridView::mouseReleaseEvent(QMouseEvent *event) {
    if (m_draggingThreshold && event->button() == Qt::LeftButton) {
        updateDraggedThreshold(event->pos());
        m_draggingThreshold = false;
        releaseMouse();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void SpikeGridView::updateDraggedThreshold(const QPoint &position) {
    if (!m_thresholdEditingEnabled || m_focusLane < 0) return;
    const CellRect r = cellRect(m_focusLane);
    if (r.w <= 2 || r.h <= 2) return;

    const double half = laneScale(m_focusLane) * 0.5;
    const double normalized =
        qBound(-1.0,
               (amplitudeY(r, 0.0) - position.y()) / ((r.h - 2) * 0.5),
               1.0);
    const double thresholdV = normalized * half;
    if (m_thresholds.size() <= m_focusLane) {
        m_thresholds.resize(m_focusLane + 1);
    }
    m_thresholds[m_focusLane] = thresholdV;
    update();
    emit thresholdDragged(thresholdV);
}

void SpikeGridView::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event);
    QPainter p(this);
    ensureLayers();
    if (m_bgPixmap.isNull()) {
        p.fillRect(rect(), m_plotBg);
        return;
    }
    p.drawPixmap(0, 0, m_bgPixmap);
    if (!m_traceLayer.isNull()) {
        p.drawPixmap(0, 0, m_traceLayer);
    }

    const int lanes = m_store ? m_store->channels() : 0;
    if (lanes <= 0 || (m_filterLanes && m_visibleLanes.isEmpty())) {
        p.setPen(m_axis);
        p.drawText(rect(), Qt::AlignCenter, m_placeholder);
        return;
    }
    if (m_focusLane == -1) {
        p.setPen(m_axis);
        p.drawText(rect(), Qt::AlignCenter, m_placeholder);
        return;
    }

    // Threshold lines and rate readouts change every refresh, so they are
    // painted live rather than baked into the cached layers.
    const bool showLabels =
        m_focusLane >= 0 || (m_cellW >= kLabelMinW && m_cellH >= kLabelMinH);
    QFont f = p.font();
    f.setPixelSize(qBound(8, m_cellH / 5, 11));
    p.setFont(f);

    const int firstLane = m_focusLane >= 0 ? m_focusLane : 0;
    const int endLane = m_focusLane >= 0 ? qMin(lanes, m_focusLane + 1) : lanes;
    for (int lane = firstLane; lane < endLane; ++lane) {
        const auto cell=cellRect(lane);
        if(m_focusLane < -1 && cell.w>4 && cell.h>4 && m_triggerCounts.value(lane)>0){
            const auto ink=m_adcPage>=0?channelSignalColor(sourceChannelForLane(lane,true,m_phaseOffset),m_plotBg):m_wave;
            QColor tint=ink;tint.setAlpha(38);
            p.fillRect(QRect(cell.x+1,cell.y+1,cell.w-2,cell.h-2),tint);
            p.fillRect(QRect(cell.x+1,cell.y+1,3,cell.h-2),ink);
        }
        const CellRect r = waveArea(cell);
        if (r.w <= 2 || r.h <= 2) continue;
        const double thr = lane < m_thresholds.size() ? m_thresholds[lane] : 0.0;
        const bool inspect=m_focusLane>=0 || lane==m_selected || lane==m_hoverLane;
        if (thr != 0.0 && (!m_fixedAdcGrid || inspect)) {
            const double half = laneScale(lane) * 0.5;
            const double rawY = amplitudeY(r, thr / half);
            const bool clipped = std::abs(thr) > half;
            const double y =
                qBound<double>(r.y + 2, rawY, r.y + r.h - 3);
            QColor c = m_threshColor;
            c.setAlpha(190);
            p.setPen(QPen(c, clipped ? 2 : 1, Qt::DashLine));
            p.drawLine(QPointF(r.x + 1, y), QPointF(r.x + r.w - 2, y));
            if (clipped && m_focusLane >= 0) {
                const QString marker =
                    QStringLiteral("%1 %2 µV")
                        .arg(rawY < y ? QStringLiteral("↑")
                                      : QStringLiteral("↓"))
                        .arg(thr * 1e6, 0, 'f', 1);
                p.setPen(c);
                p.drawText(
                    QRect(r.x + 6,
                          rawY < y ? r.y + 4 : r.y + r.h - 20,
                          r.w - 12, 16),
                    rawY < y ? Qt::AlignTop | Qt::AlignLeft
                             : Qt::AlignBottom | Qt::AlignLeft,
                    marker);
            }
        }
        if (showLabels && (!m_fixedAdcGrid || r.h>=24)) {
            const double rate = lane < m_rates.size() ? m_rates[lane] : 0.0;
            if (rate > 0.05) {
                p.setPen(rate >= 1.0 ? m_wave : m_axis);
                const QString txt = rate >= 100.0 ? QString::number(rate, 'f', 0)
                                                  : QString::number(rate, 'f', 1);
                p.drawText(QRect(r.x, r.y + r.h - f.pixelSize() - 3, r.w - 3, f.pixelSize() + 2),
                           Qt::AlignRight | Qt::AlignVCenter, txt);
            }
        }
    }

    if (m_hoverLane>=0 && m_hoverLane!=m_selected && m_focusLane < -1) {
        const auto r=cellRect(m_hoverLane);
        if(r.w>=3 && r.h>=3) {
            p.setPen(QPen(m_axis,1));p.setBrush(Qt::NoBrush);
            p.drawRect(r.x+1,r.y+1,r.w-3,r.h-3);
        }
    }
    if (m_selected >= 0 && m_selected < lanes) {
        const CellRect r = cellRect(m_selected);
        if (r.w<3 || r.h<3) return;
        p.setPen(QPen(m_selectColor, 2));
        p.setBrush(Qt::NoBrush);
        p.drawRect(r.x + 1, r.y + 1, r.w - 3, r.h - 3);
    }
}

}  // namespace ccv2
