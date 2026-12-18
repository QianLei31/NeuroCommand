#include "stack_waveform_view.h"
#include "ui/channel_presentation.h"

#include <QFontMetrics>
#include <QPainter>

#include <algorithm>
#include <cmath>
#include <limits>

namespace ccv2 {

namespace {

QColor fallbackTraceColor(int index, int count)
{
    const qreal h = std::fmod(200.0 + index * 360.0 / std::max(1, count) * 0.62, 360.0);
    return QColor::fromHslF(h / 360.0, 0.62, 0.58);
}

struct TimeTick {
    double fraction;
    QString label;
    QRectF labelBox;
};

QVector<TimeTick> timeTicks(const QRectF &plot, double extent, const QString &unit, const QFontMetrics &fm)
{
    if (!(extent>0) || !std::isfinite(extent) || plot.width()<1) return {};
    auto tick=[&](double value, bool last){
        const QString label=QString::number(value,'g',5)+(last?QStringLiteral(" ")+unit:QString());
        const double w=qMin(plot.width(),double(fm.horizontalAdvance(label)+4));
        const double f=value/extent;
        const double x=qBound(plot.left(),plot.left()+f*plot.width()-w/2,plot.right()-w);
        return TimeTick{f,label,QRectF(x,0,w,20)};
    };
    const double desired=extent/(plot.width()>580?6:4);
    const double base=std::pow(10.,std::floor(std::log10(desired)));
    double step=10*base;
    for(double m:{1.,2.,2.5,4.,5.,6.,8.,10.}) if(m*base>=desired){step=m*base;break;}
    QVector<TimeTick> ticks{tick(0,false)};
    const auto end=tick(extent,true);
    for(double t=step;t<extent;t+=step){
        const auto v=tick(t,false);
        if(v.labelBox.left()>ticks.last().labelBox.right()+8 && v.labelBox.right()<end.labelBox.left()-8)
            ticks.append(v);
    }
    ticks.append(end);
    return ticks;
}

void drawSamples(QPainter &p,const QVector<double> &data,const QRectF &plot,
                 double dx,double lo,double hi)
{
    if(data.isEmpty() || !(hi>lo) || !(dx>0)) return;
    p.save();
    p.setClipRect(plot);
    QPolygonF line;
    line.reserve(qMin<qsizetype>(data.size(),4*(int(std::ceil(plot.width()))+1)));
    auto point=[&](qsizetype i){
        line.append({plot.left()+i*dx,plot.bottom()-(data[i]-lo)/(hi-lo)*plot.height()});
    };
    auto flush=[&](){
        if(line.size()>1) p.drawPolyline(line);
        else if(!line.isEmpty()) p.drawPoint(line.first());
        line.clear();
    };
    // Keep each pixel bucket's end points and extrema in acquisition order.
    // A non-finite sample ends a segment even if the gap is sub-pixel.
    const qsizetype stride=dx>=0.5 ? 1 : qMax<qsizetype>(1,std::ceil(1.0/dx));
    for(qsizetype i=0;i<data.size();){
        if(!std::isfinite(data[i])){flush();++i;continue;}
        if(stride==1){point(i++);continue;}
        const qsizetype first=i, stop=qMin(qsizetype(data.size()),i+stride-i%stride);
        qsizetype low=i,high=i;
        while(i<stop && std::isfinite(data[i])){
            if(data[i]<data[low])low=i;
            if(data[i]>data[high])high=i;
            ++i;
        }
        const qsizetype a=qMin(low,high), b=qMax(low,high), last=i-1;
        point(first);
        if(a!=first)point(a);
        if(b!=first && b!=a)point(b);
        if(last!=first && last!=b)point(last);
    }
    flush();
    p.restore();
}

}  // namespace

StackWaveformView::StackWaveformView(QWidget *parent)
    : QWidget(parent)
{
    setMinimumSize(260, 320);
    setProperty("class", "waveform-plot");
    m_theme = {
        {QStringLiteral("bg"), QStringLiteral("#10111d")},
        {QStringLiteral("plotBg"), QStringLiteral("#11131f")},
        {QStringLiteral("grid"), QStringLiteral("#253246")},
        {QStringLiteral("axis"), QStringLiteral("#8faaca")},
        {QStringLiteral("wave"), QStringLiteral("#63e6be")},
        {QStringLiteral("title"), QStringLiteral("#a8c0dd")},
        {QStringLiteral("border"), QStringLiteral("#30363d")},
    };
}

void StackWaveformView::setChannelCount(int n)
{
    m_channelCount = n;
    m_layoutRows = n;
    m_data.resize(n);
    m_traces.clear();
    if (m_colors.size() < n) {
        m_colors.resize(n);
        for (int i = 0; i < n; ++i) {
            m_colors[i] = fallbackTraceColor(i, n);
        }
    }
    update();
}

void StackWaveformView::setPalette(const QVector<QColor> &colors)
{
    m_colors = colors;
    update();
}

void StackWaveformView::setThemePalette(const QMap<QString, QString> &palette)
{
    for (auto it = palette.cbegin(); it != palette.cend(); ++it) {
        m_theme[it.key()] = it.value();
    }
    update();
}

void StackWaveformView::setPlaceholderText(const QString &text)
{
    m_placeholder = text;
    update();
}

void StackWaveformView::setTimeSpanSeconds(double seconds)
{
    m_sampleRate = 0.0;
    m_timeSpanSeconds = qMax(0.0, seconds);
    update();
}

void StackWaveformView::setTimeWindow(int sampleCount,double sampleRate)
{
    m_sampleRate=qMax(1.0,sampleRate);
    m_timeSpanSeconds=qMax(0,sampleCount-1)/m_sampleRate;
    update();
}

void StackWaveformView::setTraces(const QVector<Trace> &traces,int layoutRows)
{
    m_layoutRows=qMax(int(traces.size()),layoutRows);
    m_traces = traces;
    m_channelCount = traces.size();
    m_data.clear();
    update();
}

void StackWaveformView::setYScaleMode(YScaleMode mode)
{
    if (m_yScaleMode == mode) {
        return;
    }
    m_yScaleMode = mode;
    update();
}

void StackWaveformView::setFixedYRange(double minimum, double maximum)
{
    if (!(maximum > minimum)) {
        return;
    }
    if (qFuzzyCompare(m_fixedYMin, minimum) && qFuzzyCompare(m_fixedYMax, maximum)) {
        return;
    }
    m_fixedYMin = minimum;
    m_fixedYMax = maximum;
    update();
}

void StackWaveformView::onPreviewBatch(const QVector<int> &channels, const QVector<QVector<double>> &samples)
{
    m_data = samples;
    m_layoutRows = samples.size();
    m_channelCount = samples.size();
    m_traces.clear();
    if (m_colors.size() < m_channelCount) {
        m_colors.resize(m_channelCount);
        for (int i = 0; i < m_channelCount; ++i) {
            m_colors[i] = fallbackTraceColor(i, m_channelCount);
        }
    }
    for (int i = 0; i < m_channelCount && i < channels.size(); ++i) {
        if (!m_colors[i].isValid()) {
            m_colors[i] = fallbackTraceColor(i, m_channelCount);
        }
    }
    update();
}

QColor StackWaveformView::colorFromTheme(const QString &key, const QColor &fallback) const
{
    const QColor color(m_theme.value(key));
    return color.isValid() ? color : fallback;
}

QRectF StackWaveformView::bandPlot(int row) const
{
    const double rowH=(height()-40.0)/qMax(1,m_layoutRows);
    const bool spacious=rowH>=80;
    const double left=spacious?(m_yScaleMode==AdaptiveYScale?100.0:61.0):(rowH<28?168.:112.);
    return QRectF(left,5+row*rowH+(spacious?28:3),qMax(1.,width()-18-left),
                  qMax(1.,rowH-(spacious?41:6)));
}

void StackWaveformView::paintEvent(QPaintEvent *)
{
    QVector<Trace> traces = m_traces;
    if (traces.isEmpty() && !m_data.isEmpty()) {
        traces.reserve(m_data.size());
        for (int i = 0; i < m_data.size(); ++i) {
            Trace trace;
            trace.data = m_data[i];
            trace.label = QStringLiteral("CH%1").arg(i);
            trace.color = (i < m_colors.size() && m_colors[i].isValid())
                              ? m_colors[i]
                              : fallbackTraceColor(i, m_data.size());
            traces.push_back(trace);
        }
    }

    QPainter p(this);
    const QColor bg=colorFromTheme("plotBg",QColor("#15191a"));
    const QColor text=colorFromTheme("title",QColor("#dce2e0"));
    const QColor axis=colorFromTheme("axis",QColor("#a4afad"));
    const QColor major=colorFromTheme("grid",QColor("#343a3b"));
    const QColor minor=colorFromTheme("minorGrid",QColor("#252a2c"));
    p.fillRect(rect(),bg);
    if(traces.isEmpty()){
        p.setPen(axis);p.drawText(rect(),Qt::AlignCenter,m_placeholder);
        return;
    }

    QFont numeric(QStringLiteral("Consolas"));numeric.setPixelSize(12);
    const double rowH=(height()-40.0)/qMax(1,m_layoutRows);
    const bool spacious=rowH>=80;
    const double span=m_timeSpanSeconds;
    const bool seconds=span>=2;
    const double extent=span>0 ? span*(seconds?1:1000) : qMax<qsizetype>(1,traces.first().data.size()-1);
    const auto ticks=timeTicks(bandPlot(0),extent,span>0?(seconds?"s":"ms"):QStringLiteral("点"),QFontMetrics(numeric));
    for(int row=0;row<traces.size();++row){
        const auto &t=traces.at(row);
        const QRectF plot=bandPlot(row);
        const double top=5+row*rowH;
        const double lx=spacious?plot.left():7;
        const double ly=spacious?top:(rowH>=28?top:top+(rowH-20)*.5);
        const QColor color=t.channel.valid()?channelSignalColor(t.channel,bg):t.color;
        QFont label=font();label.setPixelSize(spacious?13:11);label.setBold(t.focused);
        p.setFont(label);
        const QString name=t.channel.valid()?channelDisplayName(t.channel):t.label;
        const QRectF labelBox(lx+16,ly,spacious?plot.width()-20:(rowH<28?56:plot.left()-lx-20),20);
        p.setPen(QPen(color,t.focused?3:2));
        p.drawLine(QPointF(lx,ly+10),QPointF(lx+10,ly+10));
        p.setPen(t.focused?text:axis);
        p.drawText(labelBox,Qt::AlignVCenter|Qt::AlignLeft,p.fontMetrics().elidedText(name,Qt::ElideMiddle,int(labelBox.width())));

        double lo=m_fixedYMin,hi=m_fixedYMax;
        if(m_yScaleMode==AdaptiveYScale){
            lo=std::numeric_limits<double>::infinity();hi=-lo;
            for(double v:t.data) if(std::isfinite(v)){lo=qMin(lo,v);hi=qMax(hi,v);}
            if(!std::isfinite(lo))continue;
            if(hi-lo<1e-9){lo-=0.5;hi+=0.5;}
        }

        p.setFont(numeric);
        if(spacious){
            const double peak=qMax(std::abs(lo),std::abs(hi));
            const double factor=peak>=1?1.:peak>=.001?1000.:1e6;
            const QString units=factor==1?"V":factor==1000?"mV":QStringLiteral("µV");
            const int divisions=m_layoutRows==1?4:2;
            const double step=(hi-lo)*factor/divisions;
            const int digits=qBound(0,1-int(std::floor(std::log10(step))),8);
            p.setPen(axis);
            p.drawText(QRectF(0,ly,plot.left()-9,20),Qt::AlignRight|Qt::AlignVCenter,units);
            for(int j=0;j<=divisions;++j){
                const double y=plot.bottom()-plot.height()*j/divisions;
                p.setPen(j==0 || j==divisions?major:minor);
                p.drawLine(QPointF(plot.left(),y),QPointF(plot.right(),y));
                p.setPen(axis);
                const QString tick=QString::number((lo+(hi-lo)*j/divisions)*factor,'f',digits);
                p.drawText(QRectF(0,y-9,plot.left()-9,18),Qt::AlignRight|Qt::AlignVCenter,tick);
            }
        } else {
            const double peak=qMax(std::abs(lo),std::abs(hi));
            const double factor=peak>=1?1.:peak>=.001?1000.:1e6;
            const QString range=QStringLiteral("%1…%2 %3").arg(lo*factor,0,'g',3).arg(hi*factor,0,'g',3)
                .arg(factor==1?"V":factor==1000?"mV":QStringLiteral("µV"));
            QFont small=numeric;small.setPixelSize(10);p.setFont(small);p.setPen(axis);
            const QRectF box=rowH>=28?QRectF(4,top+rowH-13,plot.left()-8,13):
                                          QRectF(80,top,plot.left()-84,rowH);
            if(m_yScaleMode==AdaptiveYScale || row==0)
                p.drawText(box,Qt::AlignRight|Qt::AlignVCenter,p.fontMetrics().elidedText(range,Qt::ElideRight,int(box.width())));
            p.setPen(minor);p.drawLine(QPointF(plot.left(),plot.center().y()),QPointF(plot.right(),plot.center().y()));
        }
        for(const auto &tick:ticks){
            const double x=plot.left()+tick.fraction*plot.width();p.setPen(minor);
            p.drawLine(QPointF(x,plot.top()),QPointF(x,plot.bottom()));
        }
        const double dx=m_sampleRate>0 && span>0 ? plot.width()/(m_sampleRate*span)
                                                  : plot.width()/qMax<qsizetype>(1,t.data.size()-1);
        p.setRenderHint(QPainter::Antialiasing,true);
        p.setPen(QPen(color,t.focused?1.6:1.2));
        drawSamples(p,t.data,plot,dx,lo,hi);
        p.setRenderHint(QPainter::Antialiasing,false);
    }
    p.setFont(numeric);p.setPen(axis);
    for(const auto &tick:ticks)
        p.drawText(tick.labelBox.translated(0,height()-25),Qt::AlignCenter,tick.label);
}


} // namespace ccv2
