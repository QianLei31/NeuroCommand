#include "ui/widgets/sweep_waveform_view.h"
#include "ui/observation_controls.h"
#include "ui/channel_presentation.h"
#include <QPushButton>

#include <QPainter>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QToolButton>
#include <QToolTip>
#include <QStyle>
#include "ui/waveform_widget.h"
#include <algorithm>
#include <climits>
#include <cmath>

namespace ccv2 {

namespace {
QColor colorFrom(const QMap<QString, QString> &p, const QString &key, const QColor &fallback) {
    auto it = p.constFind(key);
    if (it == p.cend()) return fallback;
    QColor c(it.value());
    return c.isValid() ? c : fallback;
}
}  // namespace

SweepWaveformView::SweepWaveformView(QWidget *parent) : QWidget(parent) {
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setMinimumHeight(120);
    setMouseTracking(true); setFocusPolicy(Qt::StrongFocus);
    setToolTip(QStringLiteral("拖动框选采样快照；右键、双击或 Esc 返回实时扫屏。接收与录制不中断。"));
    m_zoomView = new WaveformWidget({}, this); m_zoomView->hide();
    m_zoomView->installEventFilter(this); m_zoomView->setFocusPolicy(Qt::StrongFocus);
    auto *back = plotButton(PlotTool::ResetZoom,{},m_zoomView);
    compactPlotButton(back);back->setAccessibleName(QStringLiteral("复位缩放"));
    back->setToolTip(QStringLiteral("返回实时扫屏")); back->move(4,4);
    connect(back, &QPushButton::clicked, this, &SweepWaveformView::resetZoom);
}

QString SweepWaveformView::channelLabel(int id) const {
    if(m_relativeSlotLabels || m_channelPrefix==QStringLiteral("ADC"))
        return channelDisplayName(sourceChannelForLane(id,m_relativeSlotLabels,m_labelOffset));
    return QStringLiteral("%1%2").arg(m_channelPrefix).arg(id);
}

void SweepWaveformView::setChannels(const QVector<int> &channels) {
    m_channels = channels;
    const int n = m_channels.size();
    m_colMin.fill(0.0, n);
    m_colMax.fill(0.0, n);
    m_colHas.fill(false, n);
    m_colSpike.fill(false, n);
    m_pixmapsValid = false;  // force rebuild (band layout changed)
    resetSweep();
    update();
}

void SweepWaveformView::setSampleRate(double fs) {
    m_fs = std::max(1.0, fs);
    recalcGeometry();
    resetSweep();
    update();
}

void SweepWaveformView::setTimeSpanSeconds(double seconds) {
    m_timeSpan = std::max(0.05, seconds);
    m_pixmapsValid = false;  // time grid changed
    recalcGeometry();
    resetSweep();
    update();
}

void SweepWaveformView::setYFullScaleVolts(double volts) {
    const double scale = std::max(1e-6, volts);
    if (scale == m_yFullScale) return;
    m_yFullScale = scale;
    resetSweep();
}

void SweepWaveformView::setVoltageMid(double volts) {
    if (volts == m_yMid) return;
    m_yMid = volts;
    resetSweep();
}

void SweepWaveformView::setInputReferredVoltage(bool inputReferred) {
    if (m_inputReferred == inputReferred) return;
    m_inputReferred = inputReferred;
    if (m_zoomed) resetZoom();
}

void SweepWaveformView::setThemePalette(const QMap<QString, QString> &palette) {
    m_plotBg = colorFrom(palette, QStringLiteral("plotBg"), m_plotBg);
    m_grid = colorFrom(palette, QStringLiteral("grid"), m_grid);
    m_minorGrid = colorFrom(palette, QStringLiteral("minorGrid"), m_minorGrid);
    m_axis = colorFrom(palette, QStringLiteral("axis"), m_axis);
    m_wave = colorFrom(palette, QStringLiteral("wave"), m_wave);
    m_border = colorFrom(palette, QStringLiteral("border"), m_border);
    m_zoomView->setPaletteColors({{"plotBg",m_plotBg.name()},{"bg",m_plotBg.name()},
        {"grid",m_grid.name()},{"axis",m_axis.name()},{"title",m_axis.name()},{"border",m_border.name()}});
    m_pixmapsValid = false;
    update();
}

void SweepWaveformView::setSeriesColors(const QVector<QColor> &colors) {
    m_colors = colors;
    update();
}

void SweepWaveformView::setSourceChannelColors() {
    m_colors.clear();m_colors.reserve(m_channels.size());
    for(int id:m_channels)m_colors.append(channelSignalColor(sourceChannelForLane(id,m_relativeSlotLabels,m_labelOffset),m_plotBg));
    update();
}

void SweepWaveformView::setPlaceholderText(const QString &text) {
    m_placeholder = text;
    update();
}

double SweepWaveformView::bandHeight() const {
    const int n = std::max(1, static_cast<int>(m_channels.size()));
    return static_cast<double>(m_plotH) / n;
}

double SweepWaveformView::bandTop(int idx) const {
    return m_marginT + idx * bandHeight();
}

double SweepWaveformView::valueToY(int idx, double v) const {
    const double bh = bandHeight();
    const double pad = bh * 0.08;
    const double usable = bh - 2.0 * pad;
    const double lo = m_yMid - m_yFullScale * 0.5;
    double frac = (v - lo) / m_yFullScale;   // 0 at bottom, 1 at top
    frac = std::clamp(frac, 0.0, 1.0);
    return bandTop(idx) + pad + (1.0 - frac) * usable;
}

void SweepWaveformView::recalcGeometry() {
    const QFontMetrics fm(QFont(QStringLiteral("Consolas"),8));
    m_marginL=m_relativeSlotLabels?qMax(52,fm.horizontalAdvance(channelDisplayName({255,3}))+10):52;
    m_plotW = std::max(1, width() - m_marginL - m_marginR);
    m_plotH = std::max(1, height() - m_marginT - m_marginB);
    const double totalSamples = m_fs * m_timeSpan;
    m_samplesPerColumn = std::max(1e-6, totalSamples / static_cast<double>(m_plotW));
}

void SweepWaveformView::ensurePixmaps() {
    recalcGeometry();
    const QSize sz = size();
    if (sz.width() <= 0 || sz.height() <= 0) return;
    if (!m_pixmapsValid || m_bgPixmap.size() != sz) {
        m_bgPixmap = QPixmap(sz);
        m_corePixmap = QPixmap(sz);
        rebuildBackground();
        m_corePixmap = m_bgPixmap.copy();
        m_writeX = 0;
        m_colAccum = 0.0;
        std::fill(m_colHas.begin(), m_colHas.end(), false);
        m_pixmapsValid = true;
        clearZoomCache();
    }
}

void SweepWaveformView::rebuildBackground() {
    m_bgPixmap.fill(m_plotBg);
    QPainter p(&m_bgPixmap);
    p.setRenderHint(QPainter::Antialiasing, false);

    const QRect plot(m_marginL, m_marginT, m_plotW, m_plotH);
    p.fillRect(plot, m_plotBg);

    // Vertical time grid lines, one per second.
    p.setPen(QPen(m_grid, 1));
    const double pxPerSec = m_plotW / std::max(1e-6, m_timeSpan);
    for (double t = 0.0; t <= m_timeSpan + 1e-6; t += 1.0) {
        const int x = m_marginL + static_cast<int>(std::lround(t * pxPerSec));
        if (x > m_marginL + m_plotW) break;
        p.drawLine(x, m_marginT, x, m_marginT + m_plotH);
    }

    // Per-channel band: separator + faint center baseline.
    const int n = std::max(1, static_cast<int>(m_channels.size()));
    const double bh = bandHeight();
    p.setFont(QFont(QStringLiteral("Consolas"), 8));
    for (int i = 0; i < n; ++i) {
        const int top = static_cast<int>(std::lround(bandTop(i)));
        const int mid = static_cast<int>(std::lround(bandTop(i) + bh / 2.0));
        if (i > 0) {
            p.setPen(QPen(m_border, 1));
            p.drawLine(m_marginL, top, m_marginL + m_plotW, top);
        }
        p.setPen(QPen(m_minorGrid, 1, Qt::DotLine));
        p.drawLine(m_marginL, mid, m_marginL + m_plotW, mid);
        // Channel label in left margin.
        if (i < m_channels.size()) {
            p.setPen(m_axis);
            p.drawText(QRect(2, top, m_marginL - 6, static_cast<int>(bh)),
                       Qt::AlignVCenter | Qt::AlignRight,
                       channelLabel(m_channels[i]));
        }
    }

    // Plot border + time axis labels.
    p.setPen(QPen(m_border, 1));
    p.drawRect(plot.adjusted(0, 0, -1, -1));
    p.setPen(m_axis);
    p.setFont(QFont(QStringLiteral("Consolas"), 8));
    for (double t = 0.0; t <= m_timeSpan + 1e-6; t += 1.0) {
        const int x = m_marginL + static_cast<int>(std::lround(t * pxPerSec));
        if (x > m_marginL + m_plotW) break;
        p.drawText(QRect(x - 20, m_marginT + m_plotH + 2, 40, m_marginB - 2),
                   Qt::AlignHCenter | Qt::AlignTop, QStringLiteral("%1s").arg(t, 0, 'f', 0));
    }
}

void SweepWaveformView::restoreBackgroundColumns(QPainter &p, int colStart, int nCols) {
    for (int k = 0; k < nCols; ++k) {
        int c = (colStart + k) % m_plotW;
        if (c < 0) c += m_plotW;
        m_columnFirst[c] = m_columnLast[c] = -1;
        const int x = m_marginL + c;
        p.drawPixmap(QRect(x, m_marginT, 1, m_plotH),
                     m_bgPixmap, QRect(x, m_marginT, 1, m_plotH));
    }
}

void SweepWaveformView::resetSweep() {
    m_selecting = false;
    if (m_zoomed) { m_zoomed = false; m_zoomView->hide(); emit zoomStateChanged(false); }
    clearZoomCache();
    if (m_pixmapsValid && !m_bgPixmap.isNull()) {
        m_corePixmap = m_bgPixmap.copy();
    }
    m_writeX = 0;
    m_colAccum = 0.0;
    std::fill(m_colHas.begin(), m_colHas.end(), false);
    m_hasData = false;
    update();
}

void SweepWaveformView::appendBatch(const QVector<QVector<double>> &samplesByChannel) {
    appendBatch(samplesByChannel, {});
}

void SweepWaveformView::appendBatch(const QVector<QVector<double>> &samplesByChannel,
                                    const QVector<QVector<bool>> &spikeFlags) {
    if (m_zoomed || m_selecting || m_channels.isEmpty() || samplesByChannel.size() != m_channels.size()) return;
    ensurePixmaps();
    if (m_corePixmap.isNull()) return;

    const int nCh = m_channels.size();
    const bool hasFlags = spikeFlags.size() == nCh;
    int n = INT_MAX;
    for (int i = 0; i < nCh && i < samplesByChannel.size(); ++i) {
        n = std::min<int>(n, samplesByChannel[i].size());
    }
    if (n == INT_MAX || n <= 0) return;

    QPainter p(&m_corePixmap);
    p.setRenderHint(QPainter::Antialiasing, false);

    for (int t = 0; t < n; ++t) {
        for (int i = 0; i < nCh; ++i) {
            const double v = samplesByChannel[i][t];
            m_samples[i][m_totalSamples % m_sampleCapacity] = float(v);
            if (!std::isfinite(v)) continue;
            if (!m_colHas[i]) {
                m_colMin[i] = v;
                m_colMax[i] = v;
                m_colHas[i] = true;
            } else {
                m_colMin[i] = std::min(m_colMin[i], v);
                m_colMax[i] = std::max(m_colMax[i], v);
            }
            if (hasFlags && t < spikeFlags[i].size() && spikeFlags[i][t]) {
                m_colSpike[i] = true;
            }
        }
        ++m_totalSamples;
        m_colAccum += 1.0;

        while (m_colAccum >= m_samplesPerColumn) {
            // Clear current column + a blank gap ahead (the moving sweep gap).
            restoreBackgroundColumns(p, m_writeX, kGapColumns + 1);
            m_columnFirst[m_writeX] = qMin(m_pendingFirst, m_totalSamples-1);
            m_columnLast[m_writeX] = m_totalSamples-1;
            m_pendingFirst = m_totalSamples;

            const int x = m_marginL + m_writeX;
            for (int i = 0; i < nCh; ++i) {
                if (!m_colHas[i]) continue;
                const double y1 = valueToY(i, m_colMax[i]);  // top
                const double y2 = valueToY(i, m_colMin[i]);  // bottom
                p.setPen(QPen(m_colors.value(i, m_wave), 1));
                if (std::abs(y2 - y1) < 1.0) {
                    p.drawPoint(x, static_cast<int>(std::lround(y1)));
                } else {
                    p.drawLine(QLineF(x, y1, x, y2));
                }
                if (m_colMax[i]>m_yMid+m_yFullScale*.5 || m_colMin[i]<m_yMid-m_yFullScale*.5) {
                    p.setPen(QPen(QColor(215,158,57),2));
                    if(m_colMax[i]>m_yMid+m_yFullScale*.5)p.drawPoint(QPointF(x,y1));
                    if(m_colMin[i]<m_yMid-m_yFullScale*.5)p.drawPoint(QPointF(x,y2));
                }
                if (m_colSpike[i]) {
                    const int top = static_cast<int>(std::lround(bandTop(i))) + 2;
                    p.setPen(QPen(m_spikeMark, 1));
                    p.drawLine(x, top, x, top + 4);  // small tick at band top
                    m_colSpike[i] = false;
                }
                m_colHas[i] = false;
            }

            m_writeX = (m_writeX + 1) % m_plotW;
            m_colAccum -= m_samplesPerColumn;
        }
    }

    m_hasData = true;
    update();
}

void SweepWaveformView::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event);
    QPainter painter(this);
    if (m_zoomed) return;

    if (m_channels.isEmpty()) {
        painter.fillRect(rect(), m_plotBg);
        painter.setPen(m_axis);
        painter.drawText(rect(), Qt::AlignCenter, m_placeholder);
        return;
    }

    ensurePixmaps();
    if (m_corePixmap.isNull()) {
        painter.fillRect(rect(), m_plotBg);
        return;
    }

    painter.drawPixmap(0, 0, m_corePixmap);
    const int highlighted=m_channels.indexOf(m_highlighted);
    if(highlighted>=0){painter.setPen(QPen(m_axis,1));painter.setBrush(Qt::NoBrush);painter.drawRect(QRectF(m_marginL,bandTop(highlighted),m_plotW-1,bandHeight()-1));}

    if (!m_hasData) {
        painter.setPen(m_axis);
        painter.drawText(rect(), Qt::AlignCenter, m_placeholder);
        return;
    }

    // Transient layer: sweep cursor.
    const int cx = m_marginL + m_writeX;
    painter.setPen(QPen(m_sweepCursor, 1));
    painter.drawLine(cx, m_marginT, cx, m_marginT + m_plotH);
    if (m_selecting) {
        painter.setPen(QPen(m_axis, 1, Qt::DashLine));
        QColor fill = m_wave; fill.setAlpha(35); painter.setBrush(fill);
        painter.drawRect(QRect(m_dragStart, m_dragEnd).normalized());
    }
}

void SweepWaveformView::resizeEvent(QResizeEvent *event) {
    Q_UNUSED(event);
    if (m_zoomed) { m_zoomView->setGeometry(rect()); return; }
    m_pixmapsValid = false;
    ensurePixmaps();
    update();
}

void SweepWaveformView::clearZoomCache() {
    const int n = m_channels.size();
    m_sampleCapacity = n ? int(qMin(64.0*1024*1024/(sizeof(float)*n), std::ceil(m_fs*m_timeSpan)+1)) : 0;
    m_sampleCapacity = qMax(1, m_sampleCapacity);
    m_samples.clear(); m_samples.reserve(n);
    for (int i=0;i<n;++i) m_samples.append(QVector<float>(m_sampleCapacity));
    m_columnFirst.fill(-1, qMax(1,m_plotW)); m_columnLast=m_columnFirst;
    m_totalSamples=0; m_pendingFirst=0;
}

void SweepWaveformView::resetZoom() {
    m_zoomView->resetViewZoom();
    m_pixmapsValid = false;
    resetSweep(); setFocus();
}

bool SweepWaveformView::zoomRegion(const QRect &area) {
    const QRect region = area.normalized().intersected(QRect(m_marginL,m_marginT,m_plotW,m_plotH));
    if (region.width()<5 || region.height()<5 || !m_hasData) return false;
    const int left=qBound(0,region.left()-m_marginL,m_plotW-1), right=qBound(left,region.right()-m_marginL,m_plotW-1);
    const qint64 first=m_columnFirst[left], last=m_columnLast[right];
    if (first<qMax(qint64(0),m_totalSamples-m_sampleCapacity) || last<=first) return false;
    qint64 previous=first;
    for(int col=left;col<=right;++col) {
        if(m_columnFirst[col]<previous || m_columnLast[col]<m_columnFirst[col]) return false;
        previous=m_columnFirst[col];
    }
    const int top=qBound(0,int((region.top()-m_marginT)/bandHeight()),int(m_channels.size())-1);
    const int bottom=qBound(top,int((region.bottom()-m_marginT)/bandHeight()),int(m_channels.size())-1);
    QVector<WaveformWidget::PlotSeries> traces;
    double lo=1e100, hi=-1e100;
    const double displayScale = m_inputReferred ? 1e6 : 1.0;
    // Preserve extrema when a large selection exceeds the pixel budget, never
    // stride-sample spikes away. Smaller selections retain every stored sample.
    const qint64 step=qMax(qint64(1),(last-first+1)/qMax(1000,width()*4));
    for(int lane=top;lane<=bottom;++lane) {
        WaveformWidget::PlotSeries trace; trace.color=m_colors.value(lane,m_wave);
        trace.label=channelLabel(m_channels[lane]);
        for(qint64 s=first;s<=last;s+=step) {
            qint64 a=s,b=s; double min=1e100,max=-1e100;
            for(qint64 k=s;k<=qMin(last,s+step-1);++k) {
                const double v=m_samples[lane][k%m_sampleCapacity]; if(!std::isfinite(v)) continue;
                if(v<min){min=v;a=k;} if(v>max){max=v;b=k;}
            }
            if(min>max) continue;
            lo=qMin(lo,min);hi=qMax(hi,max);
            if(a>b)std::swap(a,b);
            trace.xData << (a-first)*1000.0/m_fs;
            trace.data << (m_samples[lane][a%m_sampleCapacity] * displayScale);
            if(b!=a){
                trace.xData << (b-first)*1000.0/m_fs;
                trace.data << (m_samples[lane][b%m_sampleCapacity] * displayScale);
            }
        }
        traces << trace;
    }
    if(lo>hi)return false;
    m_zoomView->setTitle(QStringLiteral("采样快照 · %1 路 · %2 ms").arg(traces.size()).arg((last-first)*1000.0/m_fs,0,'f',3));
    m_zoomView->setAxisLabels(QStringLiteral("区间内时间 (ms)"),
                             m_inputReferred ? QStringLiteral("输入等效 (µV)")
                                             : QStringLiteral("ADC 侧 (V)"));
    m_zoomView->setMaxRenderPoints(0); m_zoomView->setSeries(traces);
    m_zoomView->setXRange(0,(last-first)*1000.0/m_fs);
    const double pad = qMax(1e-6, (hi - lo) * .1);
    m_zoomView->setYRange((lo - pad) * displayScale, (hi + pad) * displayScale);
    m_zoomed=true;m_zoomView->setGeometry(rect());m_zoomView->show();m_zoomView->raise();m_zoomView->setFocus();
    emit zoomStateChanged(true);return true;
}

void SweepWaveformView::mousePressEvent(QMouseEvent *e) {
    if(e->button()==Qt::RightButton){resetZoom();return;}
    if(e->button()!=Qt::LeftButton || !m_hasData || !QRect(m_marginL,m_marginT,m_plotW,m_plotH).contains(e->pos()))return;
    m_selecting=true;m_dragStart=m_dragEnd=e->pos();setFocus();update();
}
void SweepWaveformView::mouseMoveEvent(QMouseEvent *e) {
    if(m_selecting){m_dragEnd=e->pos();update();}
}
void SweepWaveformView::mouseReleaseEvent(QMouseEvent *e) {
    if(!m_selecting || e->button()!=Qt::LeftButton)return;
    m_dragEnd=e->pos();m_selecting=false;
    const QRect selection=QRect(m_dragStart,m_dragEnd).normalized();
    if(selection.width()<5 && selection.height()<5) {
        const int lane=qBound(0,int((m_dragStart.y()-m_marginT)/bandHeight()),int(m_channels.size())-1);
        emit channelPicked(m_channels[lane]);
    }
    if(selection.width()>=5 && selection.height()>=5 && !zoomRegion(selection))
        QToolTip::showText(e->globalPosition().toPoint(),QStringLiteral("请选择同一扫屏周期内、仍在缓存中的连续区间；不要跨过扫屏游标。"),this);
    update();
}
bool SweepWaveformView::eventFilter(QObject *object,QEvent *event) {
    if(object==m_zoomView && (event->type()==QEvent::MouseButtonDblClick ||
        (event->type()==QEvent::MouseButtonPress && static_cast<QMouseEvent*>(event)->button()==Qt::RightButton) ||
        (event->type()==QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key()==Qt::Key_Escape))) {
        resetZoom();return true;
    }
    return QWidget::eventFilter(object,event);
}

}  // namespace ccv2
