#include "ui/array_spectrum_panel.h"
#include "signal/spectrum_units.h"
#include "service/session_hub.h"
#include "core/constants.h"
#include "core/tdm_context.h"
#include "ui/channel_presentation.h"
#include "ui/observation_controls.h"
#include <QtConcurrent>
#include <QComboBox>
#include <QCheckBox>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QPainter>
#include <QHelpEvent>
#include <QToolTip>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace ccv2 {
namespace {
enum Mode { Overlay, Detail };
QColor mix(QColor a,QColor b,double t) {
    return QColor::fromRgbF(a.redF()+(b.redF()-a.redF())*t,a.greenF()+(b.greenF()-a.greenF())*t,
                            a.blueF()+(b.blueF()-a.blueF())*t);
}

}

class SpectrumCanvas : public QWidget {
public:
    explicit SpectrumCanvas(QWidget *parent=nullptr):QWidget(parent) {
        setMinimumSize(200,105);setMouseTracking(true);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    }
    void configure(std::shared_ptr<const ArraySpectrum> f,Mode m,int adc,int band,SpectrumScale nextScale){
        const double offset=nextScale.offset();
        const bool rasterChanged=f!=frame || mode!=m || range!=band ||
                                 scale.unit!=nextScale.unit || scale.logAxis()!=nextScale.logAxis() || dbOffset!=offset;
        frame=std::move(f);mode=m;selected=adc;range=band;scale=nextScale;dbOffset=offset;
        if(frame){
            if(scale.logAxis()){
                axisLo=std::floor(9+(frame->low+offset)/20);
                axisHi=std::max(axisLo+1.,std::ceil(9+(frame->high+offset)/20));
            }else if(scale.unit==SpectrumUnit::NvDensity){
                axisLo=0;const double peak=scale.value(frame->peakDb);axisHi=peak>0?1.05*peak:1.;
            }else{
                axisLo=10*std::floor((frame->low+dbOffset)/10);
                axisHi=10*std::ceil((frame->high+dbOffset)/10);
            }
        }
        if(rasterChanged) raster={};
        update();
    }
    void theme(const QMap<QString,QString> &p){
        bg=QColor(p.value("plotBg","#151a20"));axis=QColor(p.value("axis","#b3c0ce"));
        grid=QColor(p.value("grid","#34404c"));raster={};update();
    }
    QRect plot() const {return rect().adjusted(62,20,-14,-27);}
    QPair<int,int> bandBins() const {
        const int last=frame->bins()-1;const double df=frame->fs/frame->points;
        if(range==1)return {1,qMin(last,int(std::floor(200/df)))};
        if(range==2)return {qMax(1,int(std::ceil(200/df))),qMin(last,int(std::floor(5000/df)))};
        return {1,last};
    }
    QString unit() const {return scale.label();}
    QString level(double db) const {
        return QString::number(spectrumValue(scale.unit,db+dbOffset),'g',5);
    }
protected:
    bool event(QEvent *e) override {
        if(e->type()==QEvent::ToolTip && frame && mode==Detail){
            auto *h=static_cast<QHelpEvent*>(e);
            const auto r=plot();const auto b=bandBins();
            if(r.width()>1 && r.contains(h->pos()) && b.first<=b.second){
                const double fraction=double(h->pos().x()-r.left())/(r.width()-1);
                const int bin=qBound(b.first,qRound(b.first*std::pow(double(b.second)/b.first,fraction)),b.second);
                QStringList lines{QStringLiteral("ADC %1 · %2 Hz").arg(selected).arg(bin*frame->fs/frame->points)};
                const int phases=frame->rows/kChannelsTotal;
                for(int s=0;s<phases;++s)lines<<QString("%1: %2 %3").arg(channelDisplayName({selected,phases==4?s:-1}),
                    level(frame->at(selected*phases+s,bin)),unit());
                QToolTip::showText(h->globalPos(),lines.join('\n'),this);return true;
            }
        }
        return QWidget::event(e);
    }
    double unboundedY(double db,int h) const {
        const double y=scale.logAxis()?9+(db+dbOffset)/20:spectrumValue(scale.unit,db+dbOffset);
        return (axisHi-y)/(axisHi-axisLo)*(h-1);
    }
    QString axisText(double v) const {return QString::number(scale.logAxis()?std::pow(10.,v):v,'g',6);}
    bool linearNv() const {return scale.unit==SpectrumUnit::NvDensity && !scale.logAxis();}
    void makeRaster(const QSize size) {
        const int w=size.width(),h=size.height();
        raster=QImage(size,QImage::Format_RGB32);raster.fill(bg);
            // Count the connected vertical pixel spans traced by EACH curve.
            // A single outlier stays visible; overlapping lines are brighter.
            QVector<int> hits(w*(h+1),0),top(w),bottom(w);
            const auto band=bandBins();
            QVector<int> columns(band.second-band.first+1);
            for(int i=0;i<columns.size();++i)columns[i]=band.first==band.second?w/2:
                qRound(std::log(double(band.first+i)/band.first)/std::log(double(band.second)/band.first)*(w-1));
            for(int row=0;row<frame->rows;++row){
                const float *v=frame->db.constData()+row*frame->bins()+band.first;
                std::fill(top.begin(),top.end(),h);std::fill(bottom.begin(),bottom.end(),-1);
                auto stroke=[&](int x,double a,double b){
                    const double lo=qMax(0.,qMin(a,b)),hi=qMin(double(h-1),qMax(a,b));
                    if(lo<=hi){top[x]=qMin(top[x],qRound(lo));bottom[x]=qMax(bottom[x],qRound(hi));}
                };
                // Interpolate between actual log-frequency coordinates. Many
                // bins in one pixel retain their full span; a zero PSD breaks the line.
                for(int i=0;i<columns.size();++i){
                    if(!std::isfinite(v[i]) && !linearNv())continue;
                    const double end=unboundedY(v[i],h);
                    const int x1=columns[i];
                    if(i==0 || (!std::isfinite(v[i-1]) && !linearNv())){stroke(x1,end,end);continue;}
                    const int x0=columns[i-1];const double begin=unboundedY(v[i-1],h);
                    if(x0==x1){stroke(x0,begin,end);continue;}
                    double prev=begin;
                    for(int x=x0+1;x<=x1;++x){
                        double y=begin+(end-begin)*double(x-x0)/(x1-x0);
                        stroke(x,prev,y);prev=y;
                    }
                }
                for(int x=0;x<w;++x){
                    if(top[x]<=bottom[x]){++hits[x*(h+1)+top[x]];--hits[x*(h+1)+bottom[x]+1];}
                }
            }
            QVector<QRgb> colors(frame->rows+1); colors[0]=bg.rgb();
            for(int n=1;n<colors.size();++n)colors[n]=mix(bg,QColor(bg.lightness()<128?"#63cbca":"#126868"),
                .30+.70*std::log1p(n)/std::log1p(frame->rows)).rgb();
            for(int x=0;x<w;++x){int hit=0;for(int y=0;y<h;++y){
                hit+=hits[x*(h+1)+y];raster.setPixel(x,y,colors[hit]);
            }}
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);p.fillRect(rect(),bg);auto r=plot();
        if(r.width()<2 || r.height()<2)return;
        p.fillRect(r,grid);p.setPen(axis);
        if(!frame){p.drawText(r,Qt::AlignCenter,QStringLiteral("等待完整的连续采样窗口"));return;}
        const auto b=bandBins();
        if(b.second<b.first){p.drawText(r,Qt::AlignCenter,QStringLiteral("频带内无 FFT 频点"));return;}
        if(mode!=Detail){
            if(raster.size()!=r.size())makeRaster(r.size());
            p.drawImage(r.topLeft(),raster);
        }else p.fillRect(r,bg);
        QFont f=font();f.setPixelSize(11);p.setFont(f);
        {
            const int divisions=qBound(2,r.height()/35,5);
            const double rough=(axisHi-axisLo)/divisions;
            const double base=std::pow(10.,std::floor(std::log10(rough)));
            const double step=base*(rough/base<=1?1:rough/base<=2?2:rough/base<=5?5:10);
            QVector<double> ticks;
            if(scale.logAxis())ticks=densityTicks(axisLo,axisHi,divisions);
            else for(double v=std::ceil(axisLo/step)*step;v<=axisHi;v+=step)ticks<<v;
            for(double value:ticks){
                const int y=r.top()+qRound((axisHi-value)/(axisHi-axisLo)*(r.height()-1));p.setPen(QPen(grid,1,Qt::DotLine));
                p.drawLine(r.left(),y,r.right(),y);p.setPen(axis);
                p.drawText(QRect(0,y-8,r.left()-5,16),Qt::AlignRight|Qt::AlignVCenter,axisText(value));
            }
            const int phases=frame->rows/256;
            p.save();p.setClipRect(r);p.setRenderHint(QPainter::Antialiasing);
            if(mode==Detail)for(int s=0;s<phases;++s){
                const int row=selected*phases+s;
                QColor color=channelSignalColor({selected,phases==4?s:-1},bg);
                p.setPen(QPen(color,1.45));
                QPolygonF poly;poly.reserve(b.second-b.first+1);
                auto flush=[&]{if(poly.size()>1)p.drawPolyline(poly);else if(!poly.isEmpty())p.drawPoint(poly.first());poly.clear();};
                for(int k=b.first;k<=b.second;++k){
                    const double db=frame->at(row,k);if(!std::isfinite(db) && !linearNv()){flush();continue;}
                    double xf=b.second>b.first?std::log(double(k)/b.first)/std::log(double(b.second)/b.first):.5;
                    poly<<QPointF(r.left()+xf*(r.width()-1),r.top()+unboundedY(db,r.height()));
                }
                flush();
            }
            p.restore();
        }
        p.setPen(axis);p.drawText(QRect(r.left(),1,r.width(),17),Qt::AlignRight|Qt::AlignVCenter,unit());
        const double lo=b.first*frame->fs/frame->points,hi=b.second*frame->fs/frame->points;
        int lastRight=-100;
        for(int dec=int(std::floor(std::log10(lo)));dec<=int(std::ceil(std::log10(hi)));++dec)
            for(int m:{1,2,5}){
                double hz=m*std::pow(10.,dec);if(hz<lo || hz>hi || hi<=lo)continue;
                int x=r.left()+qRound(std::log(hz/lo)/std::log(hi/lo)*(r.width()-1));
                const QString txt=QString::number(hz,'g',5);int wid=p.fontMetrics().horizontalAdvance(txt)+4;
                if(x-wid/2<lastRight+4 || x+wid/2>width()-26)continue;
                p.drawText(QRect(x-wid/2,r.bottom()+3,wid,17),Qt::AlignCenter,txt);lastRight=x+wid/2;
            }
        p.drawText(width()-22,height()-9,"Hz");
    }
private:
    std::shared_ptr<const ArraySpectrum> frame;
    int selected=0,range=0;
    Mode mode=Overlay;
    SpectrumScale scale;
    double axisLo=-160,axisHi=0,dbOffset=0;
    QColor bg{"#151a20"},axis{"#b3c0ce"},grid{"#34404c"};
    QImage raster;
};

ArraySpectrumPanel::ArraySpectrumPanel(QWidget *parent):QWidget(parent) {
    setObjectName("arraySpectrumWorkspace");
    auto *root=new QHBoxLayout(this);root->setContentsMargins(0,5,0,0);root->setSpacing(10);
    auto *controls=addPlotSidebar(root,"arraySpectrumControls");
    auto *channels=addPlotSection(controls,QStringLiteral("通道"));
    m_modes=new QComboBox;m_modes->setObjectName("arraySpectrumModes");
    m_modes->addItems({QStringLiteral("全通道叠加"),QStringLiteral("单 ADC 对比")});
    channels->addRow(QStringLiteral("查看"),m_modes);
    m_adcSpin=new QSpinBox;m_adcSpin->setRange(0,255);m_adcSpin->setObjectName("arraySpectrumAdc");
    channels->addRow(QStringLiteral("ADC 编号"),m_adcSpin);
    m_adcSpin->setEnabled(false);
    auto *params=addPlotSection(controls,QStringLiteral("频谱"));
    auto *display=addPlotSection(controls,QStringLiteral("纵轴"));
    m_units=new QComboBox;m_units->setAccessibleName(QStringLiteral("频谱单位"));
    for(auto u:{SpectrumUnit::Dbfs,SpectrumUnit::DbvDensity,SpectrumUnit::NvDensity})
        m_units->addItem(unitSymbol(u),spectrumKey(u));
    display->addRow(QStringLiteral("单位"),m_units);
    m_reference=new QComboBox;m_reference->addItems({QStringLiteral("ADC 侧"),QStringLiteral("输入等效")});
    m_reference->setAccessibleName(QStringLiteral("电压参考端"));display->addRow(QStringLiteral("参考端"),m_reference);
    m_gain=new QDoubleSpinBox;m_gain->setRange(.001,1e6);m_gain->setDecimals(3);m_gain->setValue(60);
    m_gain->setSuffix(QStringLiteral("×"));m_gain->hide();
    m_gain->setToolTip(QStringLiteral("输入等效噪声密度按此手动增益折算，不写硬件。"));
    display->addRow(QStringLiteral("增益"),m_gain);
    m_fft=new QComboBox;for(int n=kArrayMinFft;n<=kArrayMaxFft;n*=2)m_fft->addItem(QString::number(n),n);
    m_fft->setToolTip(QStringLiteral("每路 FFT 点数。每路最多缓存 32768 个样本用于平均。"));
    params->addRow(QStringLiteral("FFT 点数"),m_fft);
    m_average=new QComboBox;for(int n:{1,2,4,8})m_average->addItem(QString::number(n),n);
    m_average->setCurrentIndex(2);params->addRow(QStringLiteral("平均次数"),m_average);
    m_average->setToolTip(QStringLiteral("对连续、不重叠的 Hann 窗在线性功率域取平均。"));
    m_range=new QComboBox;m_range->addItems({QStringLiteral("全频带"),QStringLiteral("≤200 Hz"),QStringLiteral("200–5000 Hz")});
    params->addRow(QStringLiteral("频带"),m_range);
    m_axisType=new QComboBox;m_axisType->addItems({QStringLiteral("对数刻度"),QStringLiteral("线性刻度")});
    m_axisType->setAccessibleName(QStringLiteral("噪声密度纵轴刻度"));display->addRow(QStringLiteral("刻度"),m_axisType);
    m_displayForm=display;
    controls->addStretch();
    auto *workspace=new QVBoxLayout;workspace->setSpacing(5);root->addLayout(workspace,1);
    auto *line=new QHBoxLayout;
    m_count=new QLabel;m_count->setProperty("role","field-label");line->addWidget(m_count);
    m_legend=new QLabel;line->addWidget(m_legend);line->addStretch();
    m_hold=new QPushButton;m_hold->setCheckable(true);compactPlotButton(m_hold);
    m_hold->setAccessibleName(QStringLiteral("冻结频谱"));line->addWidget(m_hold);
    workspace->addLayout(line);
    m_status=new QLabel;m_status->setWordWrap(true);m_status->setProperty("role","caption");workspace->addWidget(m_status);
    m_main=new SpectrumCanvas;m_main->setObjectName("arraySpectrumPlot");
    workspace->addWidget(m_main,1);
    workspace->addStretch();m_workspace=workspace;
    connect(m_adcSpin,&QSpinBox::valueChanged,this,[this](int n){m_adc=n;repaintSpectrum();});
    connect(m_modes,&QComboBox::currentIndexChanged,this,[this]{repaintSpectrum();});
    connect(m_range,&QComboBox::currentIndexChanged,this,[this]{repaintSpectrum();});
    connect(m_units,&QComboBox::currentIndexChanged,this,[this]{repaintSpectrum();});
    connect(m_reference,&QComboBox::currentIndexChanged,this,[this]{repaintSpectrum();});
    connect(m_axisType,&QComboBox::currentIndexChanged,this,[this]{repaintSpectrum();});
    connect(m_gain,&QDoubleSpinBox::valueChanged,this,[this]{repaintSpectrum();});
    connect(m_hold,&QPushButton::toggled,this,[this](bool hold){repaintSpectrum();if(!hold){m_nextComputeMs=0;m_submitted=-1;poll();}});
    auto reset=[this]{
        ++m_generation;if(m_cancel)m_cancel->store(true);
        m_submitted=-1;m_nextComputeMs=0;
        m_history.trim(m_fft->currentData().toInt()*m_average->currentData().toInt()*(m_tdm?4:1));
        clearFrame();poll();
    };
    connect(m_fft,&QComboBox::currentIndexChanged,this,[this,reset]{
        const int limit=kArrayMaxLaneSamples/m_fft->currentData().toInt();
        const int avg=qMin(limit,m_average->currentData().toInt());
        {const QSignalBlocker b(m_average);m_average->clear();
        for(int n:{1,2,4,8})if(n<=limit)m_average->addItem(QString::number(n),n);
        m_average->setCurrentIndex(m_average->findData(avg));}
        reset();
    });
    connect(m_average,&QComboBox::currentIndexChanged,this,reset);
    connect(&m_job,&QFutureWatcher<ArraySpectrum>::finished,this,[this]{
        m_busy=false;
        if(m_dead || m_jobGeneration!=m_generation || m_jobRevision!=m_history.revision ||
           !m_queue || !m_hub || m_epoch!=m_hub->timelineEpoch() || m_hold->isChecked())return;
        auto result=m_job.result();if(result.rows==0)return;
        m_frame=std::make_shared<ArraySpectrum>(std::move(result));m_interrupted=false;repaintSpectrum();
    });
    m_clock.start();m_poll.setInterval(40);connect(&m_poll,&QTimer::timeout,this,&ArraySpectrumPanel::poll);
    clearFrame();
}

ArraySpectrumPanel::~ArraySpectrumPanel(){shutdown();}
void ArraySpectrumPanel::bindScales(QDoubleSpinBox *source,QComboBox *units,QComboBox *reference,QComboBox *axis){
    m_gain->setValue(source->value());
    connect(source,&QDoubleSpinBox::valueChanged,m_gain,&QDoubleSpinBox::setValue);
    connect(m_gain,&QDoubleSpinBox::valueChanged,source,&QDoubleSpinBox::setValue);
    auto link=[](QComboBox *from,QComboBox *to){
        to->setCurrentIndex(from->currentIndex());
        QObject::connect(from,&QComboBox::currentIndexChanged,to,&QComboBox::setCurrentIndex);
        QObject::connect(to,&QComboBox::currentIndexChanged,from,&QComboBox::setCurrentIndex);
    };
    link(units,m_units);link(reference,m_reference);link(axis,m_axisType);
}
void ArraySpectrumPanel::shutdown(){
    m_dead=true;detach();if(m_job.isRunning())m_job.waitForFinished();
}
void ArraySpectrumPanel::setTheme(const QMap<QString,QString>& colors){
    m_main->theme(colors);
    setProperty("spectrumBackground",colors.value("plotBg"));repaintSpectrum();
}
void ArraySpectrumPanel::repaintSpectrum(){
    const bool detail=m_modes->currentIndex()==1;
    m_count->setText((detail?QStringLiteral("ADC %1 频谱").arg(m_adc):QStringLiteral("全通道频谱叠加"))+
        (m_tdm?QStringLiteral(" · TDM"):QStringLiteral(" · 直采"))+
        (detail?QString():QStringLiteral(" · %1 路").arg(m_tdm?1024:256)));
    m_adcSpin->setEnabled(detail);m_legend->setVisible(detail);
    m_main->setVisible(bool(m_frame));
    m_workspace->setStretch(m_workspace->count()-1,m_frame?0:1);
    setPlotTool(m_hold,m_hold->isChecked()?PlotTool::Resume:PlotTool::Pause);
    m_hold->setToolTip(m_hold->isChecked()?QStringLiteral("恢复频谱刷新"):QStringLiteral("冻结频谱（采集继续）"));
    m_hold->setEnabled(bool(m_frame));
    const auto unit=spectrumUnit(m_units->currentData().toString());
    m_displayForm->setRowVisible(m_reference,unit!=SpectrumUnit::Dbfs);
    m_displayForm->setRowVisible(m_gain,unit!=SpectrumUnit::Dbfs && m_reference->currentIndex()==1);
    m_displayForm->setRowVisible(m_axisType,unit==SpectrumUnit::NvDensity);
    SpectrumScale scale{unit,m_reference->currentIndex()==1,m_gain->value(),m_frame?m_frame->enbwHz():1,m_axisType->currentIndex()==0};
    m_main->configure(m_frame,detail?Detail:Overlay,m_adc,m_range->currentIndex(),scale);
    QStringList names;QColor bg(property("spectrumBackground").toString());if(!bg.isValid())bg=QColor("#151a20");
    for(int s=0;s<(m_tdm?4:1);++s){
        auto id=ObservationChannel{m_adc,m_tdm?s:-1};
        names<<QStringLiteral("<span style='color:%1'>● %2</span>").arg(channelSignalColor(id,bg).name(),
                  m_tdm?QString("R%1").arg(s):channelDisplayName(id));
    }
    m_legend->setText(names.join(QStringLiteral("　")));
    if(m_frame)m_status->setText(QStringLiteral("%1 路 · 每路 %2 Hz · Δf %3 Hz · Hann × %4 · 源帧 %5–%6")
        .arg(m_frame->rows).arg(m_frame->fs,0,'g',8).arg(m_frame->fs/m_frame->points,0,'g',5)
        .arg(m_frame->averages).arg(m_frame->first).arg(m_frame->end-1));
}
void ArraySpectrumPanel::clearFrame(){
    m_frame.reset();const QSignalBlocker blocker(m_hold);m_hold->setChecked(false);
    repaintSpectrum();m_status->setText(QStringLiteral("尚无频谱。开始接收或播放录制文件后显示。"));
}
void ArraySpectrumPanel::setHub(SessionHub *hub){
    detach();
    if(m_hub){disconnect(m_hub,nullptr,this,nullptr);disconnect(m_hub->tdmContext(),nullptr,this,nullptr);}
    m_hub=hub;
    if(hub){
        connect(hub,&SessionHub::stateChanged,this,[this]{sync();});
        connect(hub,&SessionHub::timelineReset,this,[this]{sync();});
        connect(hub->tdmContext(),&TdmContext::changed,this,[this]{sync();});
    }
    sync();
}
void ArraySpectrumPanel::showEvent(QShowEvent *e){QWidget::showEvent(e);sync();}
void ArraySpectrumPanel::hideEvent(QHideEvent *e){detach();QWidget::hideEvent(e);}
void ArraySpectrumPanel::detach(){
    m_poll.stop();if(m_queue && m_hub)m_hub->removeSubscriber(m_queue);
    m_queue.reset();m_history.clear();++m_generation;m_submitted=-1;m_nextComputeMs=0;
    m_interrupted=false;
    if(m_cancel)m_cancel->store(true);clearFrame();
}
void ArraySpectrumPanel::sync(){
    if(m_dead || !isVisible() || !m_hub || !m_hub->isRunning()){
        if(m_queue)detach();
        if(!m_dead && m_hub){m_tdm=m_hub->tdmContext()->enabled();repaintSpectrum();}
        return;
    }
    const auto epoch=m_hub->timelineEpoch();const double fs=m_hub->sampleRate();
    const bool tdm=m_hub->tdmContext()->enabled();
    if(m_queue && epoch==m_epoch && fs==m_rate && tdm==m_tdm)return;
    detach();m_epoch=epoch;m_rate=fs;m_tdm=tdm;
    m_queue=std::make_shared<ThreadSafeQueue<QByteArray>>(16384,16LL*1024*1024);
    m_hub->addSubscriberWithFrameOrigin(m_queue);m_poll.start();repaintSpectrum();poll();
}
void ArraySpectrumPanel::poll(){
    if(!m_queue || m_dead)return;
    const int n=m_fft->currentData().toInt(), avg=m_average->currentData().toInt();
    const int capacity=n*avg*(m_tdm?4:1);
    const auto revision=m_history.revision;
    QElapsedTimer budget;budget.start();
    QByteArray bytes;StreamBlockInfo info;qint64 dropped=0;
    while(budget.elapsed()<8 && m_queue->pop(bytes,0,&dropped,&info)){
        if(info.epoch==m_epoch)m_history.append(bytes,info,dropped,capacity);
    }
    if(m_history.revision!=revision){
        if(m_cancel)m_cancel->store(true);
        m_interrupted=true;m_submitted=-1;clearFrame();
    }
    if(m_history.frames<capacity){
        const QString reason=m_interrupted?QStringLiteral("断档后重新积累"):
            m_hub->isReplaying() && m_hub->state()!=SessionHub::State::ReplayPlaying?QStringLiteral("等待播放"):QStringLiteral("等待连续数据");
        m_status->setText(QStringLiteral("%1 路 · %2 · %3 / %4 帧 · 每路 %5 Hz")
            .arg(m_tdm?1024:256).arg(reason).arg(m_history.frames).arg(capacity).arg(m_rate/(m_tdm?4:1),0,'g',8));return;
    }
    if(m_busy || m_hold->isChecked() || m_submitted==m_history.next || m_clock.elapsed()<m_nextComputeMs)return;
    m_busy=true;m_jobGeneration=m_generation;m_jobRevision=m_history.revision;m_submitted=m_history.next;
    m_nextComputeMs=m_clock.elapsed()+1000;
    m_cancel=std::make_shared<std::atomic_bool>(false);
    if(!m_frame)m_status->setText(QStringLiteral("正在计算 %1 路频谱…").arg(m_tdm?1024:256));
    m_job.setFuture(QtConcurrent::run([buffer=m_history,n,avg,tdm=m_tdm,fs=m_rate,cancel=m_cancel]{
        return computeArraySpectrum(buffer,n,avg,tdm,fs,*cancel);
    }));
}
} // namespace ccv2
