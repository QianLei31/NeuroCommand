#include "ui/raw_overlay_panel.h"
#include "core/channel_address_state.h"
#include "core/observation_group.h"
#include "ui/observation_controls.h"
#include "core/tdm_context.h"
#include "service/session_hub.h"
#include "signal/overlay_slot_preview.h"
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include "theme/theme_manager.h"
#include <QCheckBox>
#include <QButtonGroup>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QStyle>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <bitset>
#include <thread>
#include <cmath>

namespace ccv2 {
namespace {
using Mask=std::bitset<4*kChannelsTotal>;
class Canvas final : public QWidget {
public:
    overlay::History snapshot;
    overlay::Lanes hz;
    int mode=0; // interleaved, all slots, 0/2, 1/3
    int step() const {return mode?4:1;}
    bool visible(int id) const {
        const int s=id/256;
        return mode==0?s==0:mode==1 || (s%2==mode-2);
    }
    QString traceName(int id) const {
        return mode?QStringLiteral("ADC %1 · 相对槽 %2").arg(id%256).arg(id/256):QStringLiteral("ADC %1").arg(id);
    }
    std::array<quint8,1024> colorIndex{};
    static QColor traceColor(int n){static const QColor colors[]={"#ffb649","#56b4e9","#da78c5","#37c99a","#ee7350","#a69afb"};return colors[n%6];}
    QIcon swatch(int id) const {QPixmap p(12,12);p.fill(traceColor(colorIndex[id]));return QIcon(p);}
    void pin(int id,bool on){
        if(on && !pinned[id]){
            std::array<int,6> used{};
            for(int i=0;i<1024;++i)if(pinned[i])++used[colorIndex[i]];
            colorIndex[id]=int(std::min_element(used.begin(),used.end())-used.begin());
        }
        pinned.set(id,on);
    }
    void clearPick(){hideMenu->hide();candidates->hide();candidates->clear();hits=0;marker=-1;}
    void hideTrace(int id){
        if(!visible(id) || !selected[id] || !pinned[id])return;
        if(beforeLocalEdit)beforeLocalEdit();
        selected.reset(id);pin(id,false);clearPick();rebuild();changed();
    }
    std::vector<std::pair<QRect,int>> legend;
    qint64 marker=-1;
    bool frequency() const {return filter>=int(overlay::Pass::Low);}
    int divisor() const {return (frequency() || mode)?1:overlay::divisor[filter];}
    Mask selected,pinned;
    int focusTrace=-1; // Transient shared focus is not a local pin.
    bool aligned=false,volts=true,autoY=false,holdLine=false;
    int filter=0;
    double viewMin=0,viewMax=4096;
    QColor background,gridColor,axisColor,waveColor;
    double vref=kVref,ymin=0,ymax=4096;
    QMenu *candidates=new QMenu(this);
    QMenu *hideMenu=new QMenu(this);
    int hits=0;
    bool envelope=false;
    double axisValue(double codes) const {return codes*(volts?vref:1.)/4096.;}
    qint64 start=0,end=1;
    double fs=1;
    std::function<void(qint64,int)> zoom;
    std::function<void()> changed,beforeLocalEdit;
    std::function<void(int)> focused;
    std::function<bool()> sharedPicking;
    Canvas() {
        for(int c=0;c<256;++c)selected.set(c);
        candidates->setStyleSheet(QStringLiteral("QMenu { menu-scrollable: 1; }"));
        hideMenu->setObjectName("rawOverlayHideMenu");
        hideMenu->setStyleSheet(candidates->styleSheet());
        setMinimumSize(250,170);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
        setToolTip(QStringLiteral("左键切换高亮；右键隐藏命中的高亮曲线；滚轮缩放"));
    }
    QRect plot() const {return rect().adjusted(64,22,-18,-42);}
    qint64 frameAt(int x) const {
        return start+qRound64(double(x-plot().left())*(end-start-1)/qMax(1,plot().width()-1));
    }
    void rebuild(QPoint probe=QPoint(-100,-100),bool hideAtProbe=false) {
        const auto r=plot();
        const int w=std::min(1280,r.width()), h=r.height();
        if(w<2 || h<2) return;
        const bool picking=probe.x()>=0;
        const int scale=divisor(),delta=step();
        envelope=end-start>qint64(w)*delta;
        bool anyData=false;
        double lo=1e30,hi=-1e30;
        base.fill(0);
        for(int s=0;s<4;++s){
            auto &cols=columns[s];cols.clear();if(!visible(s*256))continue;
            const auto begin=mode?(start+3-s)/4:start, stop=mode?(end+3-s)/4:end;
            cols=(frequency()||mode)?overlay::bins(hz[s],begin,stop,w):overlay::bins(snapshot,begin,stop,w,filter);
            if(cols.empty())continue;
            anyData=true;
            if(aligned){
                const auto first=cols.front().first;
                auto getBase=[&](const auto &chunks,int k){
                    for(const auto &b:chunks)if(b->first<=first && first<b->end){
                        for(int c=0;c<256;++c)base[s*256+c]=b->samples[k][first-b->first][c];
                        break;
                    }
                };
                if(frequency()||mode)getBase(hz[s],0);else getBase(snapshot,filter);
            }
            for(auto &b:cols){
                b.first=b.first*delta+s;b.last=b.last*delta+s;
                if(autoY)for(int c=0;c<256;++c)if(selected[s*256+c]){
                    lo=std::min(lo,double(b.low[c])-base[s*256+c]);hi=std::max(hi,double(b.high[c])-base[s*256+c]);
                }
            }
        }
        populated=anyData;viewMin=ymin;viewMax=ymax;
        if(autoY && lo<=hi){
            const double pad=std::max(2.,(hi-lo)*0.05/scale);
            viewMin=lo/scale-pad;viewMax=hi/scale+pad;
            if(!frequency()){viewMin=std::max(aligned?-4096.:0.,viewMin);viewMax=std::min(4096.,viewMax);}
        }
        auto py=[&](double v){return qRound((viewMax-v/scale)*(h-1)/(viewMax-viewMin));};
        auto px=[&](double f){return qBound(0,qRound((f-start)*(w-1)/qMax<qint64>(1,end-start-1)),w-1);};
        QImage img(w,h,QImage::Format_RGB32);
        const QColor bg=background.isValid()?background:palette().color(QPalette::Base);
        const bool dark=bg.lightness()<128;
        img.fill(bg);
        QPainter painter(&img);
        painter.setPen(gridColor.isValid()?gridColor:dark?QColor("#39464a"):QColor("#e0e5e8"));
        for(int i=1;i<5;++i){painter.drawLine(w*i/5,0,w*i/5,h-1);painter.drawLine(0,h*i/5,w-1,h*i/5);}
        // Difference counts per raster column: rendering cost is independent of
        // spike height, even if all 256 traces swing across the full plot.
        std::vector<int> counts(size_t(w)*(h+1),0);
        std::array<std::vector<int>,6> highlights;
        std::vector<int> usedColors;
        struct Hit {int dist=17; qint64 f=0,e=0; double lo=0,hi=0;};
        std::array<Hit,1024> found;
        const int mouseX=qRound(double(probe.x()-r.left())*(w-1)/(r.width()-1)),mouseY=probe.y()-r.top();
        for(int id=0;id<256*delta;++id)if(visible(id) && selected[id]){
            const int c=id%256,s=id/256,k=colorIndex[id];
            const bool highlighted=pinned[id] || id==focusTrace;
            if(highlighted && highlights[k].empty()){highlights[k].resize(counts.size());usedColors.push_back(k);}
            int prevX=-1,prevY=0; qint64 prevFrame=-2;double prevCode=0;
            for(const auto &b:columns[s]){
                const int x=px(0.5*(b.first+b.last));
                const int top=py(b.high[c]-base[id]),bot=py(b.low[c]-base[id]);
                qint64 from=b.first,to=b.last;double lower=b.low[c],upper=b.high[c];
                auto mark=[&](int col,int a,int z) {
                    if(a>z)std::swap(a,z);
                    a=std::max(0,a);z=std::min(h-1,z);
                    if(a>z)return;
                    auto *p=counts.data()+size_t(col)*(h+1);
                    ++p[a];--p[z+1];
                    if(picking && (!hideAtProbe || pinned[id]) && std::abs(col-mouseX)<=4){
                        const int dx=col-mouseX,dy=std::max({0,a-mouseY,mouseY-z}),dist=dx*dx+dy*dy;
                        if(dist<=16 && (dist<found[id].dist || (dist==found[id].dist && from==to)))
                            found[id]={dist,from,to,lower,upper};
                    }
                    if(highlighted){
                        auto *p=highlights[k].data()+size_t(col)*(h+1);++p[a];--p[z+1];
                    }
                };
                if(b.first!=b.last){
                    // A bin has extrema, but not their time order. Render its
                    // occupied range; never interpolate between bin centres.
                    for(int j=px(b.first);j<=px(b.last);++j)mark(j,top,bot);
                    prevX=-1;continue;
                }
                if(prevFrame+delta==b.first && prevX>=0 && x>prevX){
                    from=prevFrame;lower=std::min(prevCode,double(b.low[c]));upper=std::max(prevCode,double(b.high[c]));
                    int last=prevY;
                    for(int j=prevX+1;j<=x;++j){
                        const int y=holdLine?(j==x?top:prevY):prevY+qRound(double(top-prevY)*(j-prevX)/(x-prevX));
                        mark(j,last,y);last=y;
                    }
                }
                from=b.first;lower=b.low[c];upper=b.high[c];mark(x,top,bot);
                if(highlighted && end-start<delta*w/5)
                    for(int j=std::max(0,x-1);j<=std::min(w-1,x+1);++j)mark(j,top-1,top+1);
                prevX=x;prevY=top;prevFrame=b.last;prevCode=b.low[c];
            }
        }
        painter.end();
        std::array<QRgb,257> ink;
        for(int n=1;n<=256;++n) {
            const double t=qMin(1.0,0.38+std::log2(n)*0.078);
            const QColor fg=waveColor.isValid()?waveColor:dark?QColor("#a6d4d9"):QColor("#26565e");
            ink[n]=qRgb(bg.red()+(fg.red()-bg.red())*t,bg.green()+(fg.green()-bg.green())*t,bg.blue()+(fg.blue()-bg.blue())*t);
        }
        std::array<QRgb,6> pinInk{};for(int k:usedColors)pinInk[k]=traceColor(k).rgb();
        for(int x=0;x<w;++x){
            int n=0;std::array<int,6> active{};
            for(int y=0;y<h;++y){
                const auto at=size_t(x)*(h+1)+y;
                n+=counts[at];int color=-1;
                for(int k:usedColors){active[k]+=highlights[k][at];if(active[k])color=k;}
                if(n>0)reinterpret_cast<QRgb*>(img.scanLine(y))[x]=color>=0?pinInk[color]:ink[qMin(n,256)];
            }
        }
        if(picking && hideAtProbe){
            QVector<int> targets;
            for(int id=0;id<1024;++id)if(found[id].dist<=16)targets.append(id);
            if(targets.size()==1){hideTrace(targets.first());return;}
            if(!targets.isEmpty()){
                hideMenu->clear();
                hideMenu->addSection(QStringLiteral("从叠图隐藏"));
                for(int id:targets){
                    auto *a=hideMenu->addAction(swatch(id),traceName(id));a->setData(id);
                    connect(a,&QAction::triggered,this,[this,id](){hideTrace(id);});
                }
                hideMenu->popup(mapToGlobal(probe+QPoint(4,4)));
            }
        }else if(picking){
            clearPick();marker=frameAt(probe.x());int unique=-1;
            for(int id=0;id<1024;++id)if(found[id].dist<=16){
                const auto &hit=found[id];
                if(!hits)candidates->addSection(QStringLiteral("帧 %1 至 %2 · 选择曲线").arg(hit.f).arg(hit.e));
                ++hits;unique=id;
                auto *a=candidates->addAction(QStringLiteral("%1   [%2, %3] · %4 至 %5 %6 · 帧 %7:%8")
                    .arg(traceName(id)).arg(hit.lo/scale).arg(hit.hi/scale)
                    .arg(axisValue((hit.lo-base[id])/scale),0,'f',4).arg(axisValue((hit.hi-base[id])/scale),0,'f',4)
                    .arg(volts?"V":"FS").arg(hit.f).arg(hit.e));
                if(sharedPicking && sharedPicking()){
                    connect(a,&QAction::triggered,this,[this,id](){focused(id);});
                    continue;
                }
                a->setData(id);a->setCheckable(true);a->setChecked(pinned[id]);if(pinned[id])a->setIcon(swatch(id));
                connect(a,&QAction::triggered,this,[this,id](bool on){pin(id,on);rebuild();changed();if(on && focused)focused(id);});
            }
            if(hits==1){
                if(sharedPicking && sharedPicking()){focused(unique);changed();return;}
                pin(unique,!pinned[unique]);candidates->actions().last()->setChecked(pinned[unique]);rebuild();changed();
                if(pinned[unique] && focused)focused(unique);
                return;
            }
            if(hits>1)candidates->popup(mapToGlobal(probe+QPoint(4,4)));
            changed();
        }
        raster=std::move(img);
        update();
    }
protected:
    void resizeEvent(QResizeEvent *) override {rebuild();}
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);const auto r=plot();p.drawImage(r,raster);
        p.setPen(axisColor.isValid()?axisColor:palette().color(QPalette::WindowText));
        const auto unit=volts?QStringLiteral("V"):QStringLiteral("FS");
        p.drawText(6,16,aligned?QStringLiteral("Δ %1").arg(unit):unit);
        for(int i=0;i<=5;++i){
            const auto y=r.top()+(r.height()-1)*i/5;
            p.drawText(QRect(0,y-9,57,18),Qt::AlignRight|Qt::AlignVCenter,
                       QString::number(axisValue(viewMax-(viewMax-viewMin)*i/5.),'f',axisValue(viewMax-viewMin)<0.05?4:3));
        }
        p.drawText(r.left(),r.bottom()+22,QStringLiteral("0 ms"));
        p.drawText(QRect(r.left(),r.bottom()+3,r.width(),26),Qt::AlignRight|Qt::AlignVCenter,
                   QStringLiteral("%1 ms").arg(1000.0*(end-start-1)/qMax(1.0,fs),0,'g',5));
        if(marker>=start && marker<end && populated){
            const int x=r.left()+qRound(double(marker-start)*(r.width()-1)/qMax<qint64>(1,end-start-1));
            p.save();p.setPen(QPen(axisColor.isValid()?axisColor:palette().color(QPalette::Highlight),1,Qt::DashLine));
            p.drawLine(x,r.top(),x,r.bottom());
            const auto tag=QStringLiteral("帧 %1").arg(marker);
            const int tx=qBound(r.left(),x+4,std::max(r.left(),r.right()-p.fontMetrics().horizontalAdvance(tag)-4));
            p.drawText(tx,r.bottom()-5,tag);p.restore();
        }
        legend.clear();int shown=0;
        for(int id=0;id<1024 && shown<6;++id)if(visible(id) && pinned[id]){
            const QString name=traceName(id);
            const int wide=p.fontMetrics().horizontalAdvance(name)+24;
            QRect tag(r.right()-wide-5,r.top()+5+shown*21,wide,20);legend.emplace_back(tag,id);
            p.fillRect(tag,background.isValid()?background:palette().base().color());
            p.fillRect(QRect(tag.left()+3,tag.center().y()-2,12,4),traceColor(colorIndex[id]));
            p.drawText(tag.adjusted(19,0,0,0),Qt::AlignLeft|Qt::AlignVCenter,name);++shown;
        }
        if(!populated || !hasSelection())
            p.drawText(r,Qt::AlignCenter,!hasSelection()?QStringLiteral("未选择通道"):QStringLiteral("等待数据"));
    }
    void wheelEvent(QWheelEvent *e) override {
        if(!snapshot.empty() && plot().contains(e->position().toPoint()) && e->angleDelta().y()){
            zoom(frameAt(qRound(e->position().x())),e->angleDelta().y()>0?1:-1);e->accept();
        }
    }
    void mousePressEvent(QMouseEvent *e) override {
        const bool hide=e->button()==Qt::RightButton;
        if(!hide && e->button()!=Qt::LeftButton)return;
        for(const auto &entry:legend)if(entry.first.contains(e->pos())){
            if(hide)hideTrace(entry.second);
            else {pin(entry.second,false);clearPick();rebuild();changed();}
            return;
        }
        if(plot().contains(e->pos()) && populated && (!hide || pinned.any()))rebuild(e->pos(),hide);
    }
public:
    int selectionCount() const {int n=0;for(int id=0;id<1024;++id)if(visible(id)&&selected[id])++n;return n;}
    bool hasSelection() const {return selectionCount()!=0;}
private:
    bool populated=false;
    QImage raster;
    std::array<std::vector<overlay::Bin>,4> columns;
    std::array<double,1024> base{};
};
}

struct RawOverlayPanel::Impl {
    RawOverlayPanel *page;
    SessionHub *hub;
    ChannelAddressState *map;
    ObservationGroup *shared=nullptr;
    QComboBox *source=observationSource();
    QLabel *sourceLabel=new QLabel(QStringLiteral("通道来源"));
    QFormLayout *channels=nullptr,*signal=nullptr;
    QPushButton *useGroup=new QPushButton(QStringLiteral("共享高亮"));
    Mask localSelection;
    Canvas *canvas=new Canvas;
    QLabel *status=new QLabel;
    QPushButton *choose=new QPushButton;
    QComboBox *span=new QComboBox;
    QCheckBox *align=new QCheckBox(QStringLiteral("首点对齐"));
    QPushButton *pause=new QPushButton,*pins=new QPushButton;
    QButtonGroup *modeButtons;
    QComboBox *slotGroup=new QComboBox;
    Mask rawSelection,slotSelection,rawPins,slotPins;
    std::array<quint8,1024> rawColors{},slotColors{};
    bool tdmEnabled=false;
    QComboBox *rate=new QComboBox,*filter=new QComboBox,*line=new QComboBox;
    QCheckBox *fit=new QCheckBox(QStringLiteral("自适应 Y 轴"));
    QComboBox *unit=new QComboBox;
    QDoubleSpinBox *ref=new QDoubleSpinBox,*low=new QDoubleSpinBox,*high=new QDoubleSpinBox;
    QDoubleSpinBox *cutLow=new QDoubleSpinBox,*cutHigh=new QDoubleSpinBox;
    QWidget *cutRow=new QWidget;
    QLabel *cutHint=new QLabel;
    overlay::History desired;
    std::shared_ptr<overlay::HzPreview> cache;
    std::shared_ptr<overlay::SlotPreview> slotCache;
    quint64 revision=0;
    bool busy=false;
    QTimer timer;
    std::shared_ptr<ThreadSafeQueue<QByteArray>> queue;
    std::thread reader;
    std::atomic_bool stop{false};
    QMutex mutex;
    overlay::History history;
    quint64 epoch=0;
    qint64 gaps=0,viewGaps=0,center=-1;
    explicit Impl(RawOverlayPanel *p,SessionHub *h,ChannelAddressState *m):page(p),hub(h),map(m) {
        auto *layout=new QHBoxLayout(page);
        layout->setContentsMargins(6,6,6,6);layout->setSpacing(10);
        auto *left=addPlotSidebar(layout,"rawOverlayControls");
        channels=addPlotSection(left,QStringLiteral("通道"));
        sourceLabel->setProperty("role","field-label");
        channels->addRow(sourceLabel,source);channels->setRowVisible(source,false);
        auto *bar=new QHBoxLayout;bar->setSpacing(6);channels->addRow(QStringLiteral("模式"),bar);
        slotSelection.set();
        modeButtons=new QButtonGroup(page);modeButtons->setObjectName("rawOverlayModes");
        for(int i=0;i<2;++i){
            auto *button=new QPushButton(i?QStringLiteral("TDM"):QStringLiteral("直采"));
            button->setObjectName("paneSubTab");button->setCheckable(true);modeButtons->addButton(button,i);
            bar->addWidget(button,1);
        }
        modeButtons->button(0)->setChecked(true);
        slotGroup->setObjectName("rawOverlaySlots");
        slotGroup->addItems({QStringLiteral("全部槽位"),QStringLiteral("槽 0/2"),QStringLiteral("槽 1/3")});
        channels->addRow(slotGroup);channels->setRowVisible(slotGroup,false);
        choose->setObjectName("rawOverlaySelect");choose->setProperty("variant","primary");channels->addRow(choose);
        auto *load=new QPushButton(QStringLiteral("从通道图载入"));
        load->setProperty("variant","secondary");
        useGroup->setProperty("variant","secondary");useGroup->setEnabled(false);
        useGroup->setToolTip(QStringLiteral("将当前高亮的曲线加入共享观察组"));
        auto *channelActions=new QHBoxLayout;channelActions->setSpacing(6);
        channelActions->addWidget(load,1);channelActions->addWidget(useGroup,1);
        channels->addRow(channelActions);useGroup->hide();
        localSelection=canvas->selected;
        QObject::connect(useGroup,&QPushButton::clicked,page,[this](){
            if(!shared)return;
            QVector<ObservationChannel> list;
            for(int id=0;id<1024;++id)if(canvas->visible(id)&&canvas->pinned[id])
                list.append({id%256,canvas->mode?id/256:-1});
            shared->add(list);
        });
        QObject::connect(source,&QComboBox::currentIndexChanged,page,[this](){applyGroup();});
        useGroup->setObjectName("shareHighlighted");
        for(int ms:{1,5,20,100,250,500,1000})span->addItem(QStringLiteral("%1 ms").arg(ms),ms);
        span->setCurrentIndex(6);
        pause->setCheckable(true);pause->setToolTip(QStringLiteral("冻结 / 恢复叠图（采集继续）"));
        compactPlotButton(pause);pause->setAccessibleName(QStringLiteral("冻结叠图"));
        setPlotTool(pause,PlotTool::Pause);
        canvas->candidates->setObjectName("rawOverlayCandidates");
        auto *pinnedMenu=new QMenu(pins);pins->setMenu(pinnedMenu);pins->setProperty("variant","secondary");
        pins->setObjectName("rawOverlayPins");
        auto *plotActions=new QHBoxLayout;plotActions->setSpacing(6);
        plotActions->addWidget(pins,1);plotActions->addWidget(pause);channels->addRow(plotActions);
        QObject::connect(canvas->candidates,&QMenu::aboutToShow,page,[this](){
            for(auto *a:canvas->candidates->actions())if(a->isCheckable())a->setChecked(canvas->pinned[a->data().toInt()]);
        });
        QObject::connect(pinnedMenu,&QMenu::aboutToShow,page,[this,pinnedMenu](){
            pinnedMenu->clear();
            auto *clear=pinnedMenu->addAction(QStringLiteral("清除全部高亮"));
            QObject::connect(clear,&QAction::triggered,page,[this](){canvas->pinned.reset();canvas->clearPick();canvas->rebuild();labels();});
            pinnedMenu->addSeparator();
            for(int c=0;c<1024;++c)if(canvas->visible(c) && canvas->pinned[c]){
                auto *a=pinnedMenu->addAction(canvas->swatch(c),canvas->traceName(c));a->setCheckable(true);a->setChecked(true);
                QObject::connect(a,&QAction::triggered,page,[this,c](){canvas->pin(c,false);canvas->clearPick();canvas->rebuild();labels();});
            }
        });
        signal=addPlotSection(left,QStringLiteral("波形"));
        signal->addRow(QStringLiteral("时间窗"),span);
        signal->addRow(QStringLiteral("刷新"),rate);
        for(int hz:{1,2,5,10,20})rate->addItem(QStringLiteral("%1 Hz").arg(hz),hz);
        rate->setCurrentIndex(2);rate->setObjectName("rawOverlayRate");
        signal->addRow(QStringLiteral("滤波"),filter);
        filter->addItems({QStringLiteral("原始"),QStringLiteral("4 点均值"),QStringLiteral("16 点均值"),
                          QStringLiteral("低通"),QStringLiteral("高通"),QStringLiteral("带通"),QStringLiteral("Open Ephys 1.0.2 带通")});
        filter->setObjectName("rawOverlayFilter");filter->setToolTip(QStringLiteral("仅滤波显示数据；交织 TDM 禁用以免混合不同槽位"));
        signal->addRow(QStringLiteral("连线"),line);
        line->addItems({QStringLiteral("线性"),QStringLiteral("阶梯保持")});line->setObjectName("rawOverlayLine");
        line->setToolTip(QStringLiteral("放大到逐点时生效；总览显示每个时间桶的最小值和最大值"));
        signal->addRow(cutRow);
        auto *cuts=new QFormLayout(cutRow);cuts->setContentsMargins(0,0,0,0);cuts->setSpacing(5);
        cuts->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        cuts->addRow(QStringLiteral("下截止"),cutLow);
        cuts->addRow(QStringLiteral("上截止"),cutHigh);
        for(auto *s:{cutLow,cutHigh}){
            s->setDecimals(1);s->setRange(0.1,1000000);s->setSuffix(" Hz");s->setKeyboardTracking(false);
        }
        cutLow->setValue(300);cutHigh->setValue(3000);cutLow->setObjectName("rawOverlayCutLow");cutHigh->setObjectName("rawOverlayCutHigh");
        cutHint->setProperty("role","caption");cutHint->setWordWrap(true);cuts->addRow(cutHint);
        signal->setRowVisible(cutRow,false);
        auto *axis=addPlotSection(left,QStringLiteral("纵轴"));
        unit->addItems({"V","FS"});axis->addRow(QStringLiteral("单位"),unit);
        fit->setObjectName("rawOverlayAutoY");axis->addRow(fit);
        for(auto *s:{low,high}){s->setDecimals(4);s->setKeyboardTracking(false);}
        axis->addRow(QStringLiteral("下限"),low);
        axis->addRow(QStringLiteral("上限"),high);
        ref->setDecimals(3);ref->setRange(0.1,10);ref->setSingleStep(0.1);ref->setValue(kVref);ref->setSuffix(" V");
        axis->addRow(QStringLiteral("Vref"),ref);axis->addRow(align);
        left->addStretch(1);
        low->setObjectName("rawOverlayLow");high->setObjectName("rawOverlayHigh");ref->setObjectName("rawOverlayVref");
        unit->setObjectName("rawOverlayUnit");
        auto *right=new QVBoxLayout;right->setSpacing(6);layout->addLayout(right,1);
        auto *title=new QLabel(QStringLiteral("原始波形叠图"));title->setObjectName("title");right->addWidget(title);
        right->addWidget(canvas,1);
        auto *strip=new QWidget;strip->setProperty("role","page-control-panel");
        auto *foot=new QHBoxLayout(strip);foot->setContentsMargins(8,4,8,4);
        status->setProperty("role","data-value");status->setWordWrap(true);
        foot->addWidget(status);right->addWidget(strip);
        timer.setInterval(200);
        canvas->setObjectName("rawOverlayCanvas");status->setObjectName("rawOverlayStatus");
        pause->setObjectName("rawOverlayFreeze");span->setObjectName("rawOverlaySpan");
        QObject::connect(&timer,&QTimer::timeout,page,[this](){refresh();});
        QObject::connect(rate,&QComboBox::currentIndexChanged,page,[this](){timer.setInterval(1000/rate->currentData().toInt());labels();});
        QObject::connect(line,&QComboBox::currentIndexChanged,page,[this](int i){canvas->holdLine=i==1;canvas->rebuild();});
        QObject::connect(fit,&QCheckBox::toggled,page,[this](bool on){
            canvas->autoY=on;low->setEnabled(!on);high->setEnabled(!on);canvas->rebuild();
        });
        fit->setChecked(true); // Open on the signal, not on a 0–1.8 V band.
        auto syncAxis=[this](){
            QSignalBlocker a(low),b(high);
            const double scale=canvas->volts?canvas->vref:1.;
            for(auto *s:{low,high}){
                s->setRange((canvas->aligned || canvas->frequency())?-scale:0.,scale);
                s->setSingleStep(scale/100.);
            }
            low->setValue(canvas->axisValue(canvas->ymin));high->setValue(canvas->axisValue(canvas->ymax));
            if(high->value()<=low->value()){
                if(low->value()+0.0001<=scale)high->setValue(low->value()+0.0001);
                else low->setValue(high->value()-0.0001);
            }
            canvas->ymin=low->value()*4096./scale;canvas->ymax=high->value()*4096./scale;
            low->setMaximum(high->value()-0.0001);high->setMinimum(low->value()+0.0001);
            canvas->candidates->clear();canvas->hits=0;canvas->rebuild();labels();
        };
        auto applyBounds=[this,syncAxis](){
            const double codes=4096./(canvas->volts?canvas->vref:1.);
            canvas->ymin=low->value()*codes;canvas->ymax=high->value()*codes;syncAxis();
        };
        QObject::connect(low,&QDoubleSpinBox::valueChanged,page,[applyBounds](double){applyBounds();});
        QObject::connect(high,&QDoubleSpinBox::valueChanged,page,[applyBounds](double){applyBounds();});
        QObject::connect(unit,&QComboBox::currentIndexChanged,page,[this,syncAxis](int index){canvas->volts=index==0;syncAxis();});
        QObject::connect(ref,&QDoubleSpinBox::valueChanged,page,[this,syncAxis](double v){canvas->vref=v;syncAxis();});
        QObject::connect(align,&QCheckBox::toggled,page,[this,syncAxis](bool v){
            canvas->aligned=v;canvas->ymin=(v || canvas->frequency())?-4096.:0.;canvas->ymax=4096.;syncAxis();
        });
        syncAxis();
        QObject::connect(filter,&QComboBox::currentIndexChanged,page,[this,syncAxis](int i){
            const bool old=canvas->frequency();
            canvas->filter=i;
            if(!canvas->aligned && old!=canvas->frequency())canvas->ymin=canvas->frequency()?-4096.:0.;
            canvas->hz={};syncAxis();configureFilter();
        });
        for(auto *s:{cutLow,cutHigh})QObject::connect(s,&QDoubleSpinBox::valueChanged,page,[this](){configureFilter();});
        QObject::connect(choose,&QPushButton::clicked,page,[this](){select();});
        QObject::connect(load,&QPushButton::clicked,page,[this](){
            Mask mask;for(int c:map->selectedGlobalChannels())if(c>=0 && c<256)
                for(int s=0;s<(canvas->mode?4:1);++s)if(canvas->visible(s*256+c))mask.set(s*256+c);
            canvas->candidates->clear();canvas->hits=0;
            makeLocal();canvas->selected=mask;localSelection=mask;canvas->pinned&=mask;canvas->rebuild();labels();
        });
        QObject::connect(pause,&QPushButton::toggled,page,[this](bool held){
            setPlotTool(pause,held?PlotTool::Resume:PlotTool::Pause);
            pause->setAccessibleName(held?QStringLiteral("恢复叠图"):QStringLiteral("冻结叠图"));
            if(!held){center=-1;refresh();}
            else if(!canvas->snapshot.empty())desired=canvas->snapshot;
            labels();
        });
        QObject::connect(span,&QComboBox::currentIndexChanged,page,[this](){layoutView();});
        canvas->changed=[this](){if(!shared || !followsObservation(source))localSelection=canvas->selected;labels();};
        canvas->beforeLocalEdit=[this](){makeLocal();};
        canvas->sharedPicking=[this](){return shared && followsObservation(source);};
        canvas->focused=[this](int id){if(shared)shared->focus({id%256,canvas->mode?id/256:-1},canvas->mode!=0);};
        canvas->zoom=[this](qint64 f,int dir){
            center=pause->isChecked()?f:-1;
            span->setCurrentIndex(qBound(0,span->currentIndex()-dir,span->count()-1));layoutView();
        };
        QObject::connect(hub,&SessionHub::timelineReset,page,[this](quint64,qint64){clearView();});
        auto applyMode=[this](){
            const bool split=modeButtons->checkedId()==1;
            channels->setRowVisible(slotGroup,split);
            const int m=split?slotGroup->currentIndex()+1:0;
            if(canvas->mode==m)return;
            if(bool(m)!=bool(canvas->mode)){
                (m?rawSelection:slotSelection)=localSelection;(m?rawPins:slotPins)=canvas->pinned;
                (m?rawColors:slotColors)=canvas->colorIndex;
                localSelection=m?slotSelection:rawSelection;canvas->pinned=m?slotPins:rawPins;
                canvas->colorIndex=m?slotColors:rawColors;
            }
            canvas->mode=m;canvas->clearPick();filter->setEnabled(!tdmEnabled || m);
            if(tdmEnabled && !m)filter->setCurrentIndex(0);
            applyGroup();configureFilter();
        };
        QObject::connect(modeButtons,&QButtonGroup::idClicked,page,applyMode);
        QObject::connect(slotGroup,&QComboBox::currentIndexChanged,page,applyMode);
        auto tdmMode=[this](){
            const bool enabled=hub->tdmContext()->enabled(),restart=bool(queue) && tdmEnabled!=enabled;
            if(restart)detach();
            const bool changedMode=tdmEnabled!=enabled;
            tdmEnabled=enabled;
            if(changedMode)modeButtons->button(enabled?1:0)->click();
            if(enabled && !canvas->mode)filter->setCurrentIndex(0);
            filter->setEnabled(!enabled || canvas->mode);if(restart)startReader();labels();
        };
        QObject::connect(hub->tdmContext(),&TdmContext::changed,page,tdmMode);
        canvas->fs=qMax(1.,hub->sampleRate());tdmMode();
        labels();
    }
    void makeLocal(){
        if(!shared || !followsObservation(source))return;
        localSelection=canvas->selected;
        const QSignalBlocker blocker(source);source->setCurrentIndex(1);
    }
    void applyGroup(){
        Mask next=localSelection;
        if(shared && followsObservation(source) && !shared->channels().isEmpty()){
            next.reset();
            for(int id=0;id<(canvas->mode?1024:256);++id)
                if(shared->includes(id%256,canvas->mode?id/256:-1))next.set(id);
        }
        canvas->selected=next;canvas->pinned&=next;
        canvas->focusTrace=-1;
        if(shared && followsObservation(source)){
            const auto f=shared->focusedChannel();
            if(f.valid() && bool(canvas->mode)==(f.slot>=0)){
                const int id=canvas->mode?f.slot*256+f.adc:f.adc;
                if(canvas->visible(id)&&next[id])canvas->focusTrace=id;
            }
        }
        canvas->clearPick();canvas->rebuild();labels();
    }
    void labels(){
        QStringList pinsList;
        for(int c=0;c<1024;++c)if(canvas->visible(c)&&canvas->pinned[c])pinsList<< (canvas->mode?canvas->traceName(c):QString::number(c));
        useGroup->setEnabled(!pinsList.empty());
        pins->setText(QStringLiteral("已高亮 %1").arg(pinsList.size()));pins->setEnabled(!pinsList.empty());
        choose->setText(QStringLiteral("选择通道 (%1/%2)").arg(canvas->selectionCount()).arg(canvas->mode==1?1024:canvas->mode?512:256));
        status->setText(QStringLiteral("%1   ·   %2   ·   %3   ·   预览缺帧 %4   ·   高亮 %5")
            .arg(pause->isChecked()?QStringLiteral("冻结"):rate->currentText())
            .arg((canvas->mode?QStringLiteral("相对槽 · %1 Hz/路 · %2").arg(canvas->fs/4,0,'g',7).arg(filter->currentText()):
                  hub->tdmContext()->enabled()?QStringLiteral("TDM · ADC 交织原码"):filter->currentText())
                  +" · "+(canvas->envelope?QStringLiteral("极值包络"):line->currentText()))
            .arg(canvas->snapshot.empty()?QStringLiteral("无数据"):QStringLiteral("源帧 %1–%2").arg(canvas->start).arg(canvas->end-1))
            .arg(viewGaps).arg(pinsList.empty()?QStringLiteral("无"):pinsList.mid(0,3).join(",")+(pinsList.size()>3?"…":"")));
    }
    void select(){
        QDialog dlg(page);dlg.setWindowTitle(QStringLiteral("叠图通道"));auto *l=new QVBoxLayout(&dlg);
        const bool split=canvas->mode!=0;
        auto *grid=new QTableWidget(split?256:16,split?4:16);
        if(split){
            grid->setHorizontalHeaderLabels({QStringLiteral("相对槽 0"),QStringLiteral("相对槽 1"),QStringLiteral("相对槽 2"),QStringLiteral("相对槽 3")});
            QStringList names;for(int c=0;c<256;++c)names<<QStringLiteral("ADC %1").arg(c);
            grid->setVerticalHeaderLabels(names);
            for(int s=0;s<4;++s)grid->setColumnHidden(s,!canvas->visible(s*256));
        }else{grid->horizontalHeader()->hide();grid->verticalHeader()->hide();grid->verticalHeader()->setSectionResizeMode(QHeaderView::Stretch);}
        grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        grid->setSelectionMode(QAbstractItemView::NoSelection);
        std::vector<std::pair<int,QTableWidgetItem*>> items;
        for(int id=0;id<1024;++id)if(canvas->visible(id)){
            auto *item=new QTableWidgetItem(split?canvas->traceName(id):QString::number(id));
            item->setFlags(Qt::ItemIsEnabled|Qt::ItemIsUserCheckable);item->setCheckState(canvas->selected[id]?Qt::Checked:Qt::Unchecked);
            grid->setItem(split?id%256:id/16,split?id/256:id%16,item);items.emplace_back(id,item);
        }
        l->addWidget(grid);
        auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
        for(bool on:{true,false})QObject::connect(buttons->addButton(on?QStringLiteral("全选"):QStringLiteral("清空"),QDialogButtonBox::ActionRole),
            &QPushButton::clicked,&dlg,[&items,on](){for(auto &entry:items)entry.second->setCheckState(on?Qt::Checked:Qt::Unchecked);});
        QObject::connect(buttons,&QDialogButtonBox::accepted,&dlg,&QDialog::accept);
        QObject::connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);
        l->addWidget(buttons);dlg.resize(860,520);
        if(dlg.exec()!=QDialog::Accepted)return;
        makeLocal();
        canvas->candidates->clear();canvas->hits=0;
        for(auto &entry:items)canvas->selected.set(entry.first,entry.second->checkState()==Qt::Checked);
        localSelection=canvas->selected;canvas->pinned&=canvas->selected;canvas->rebuild();labels();
    }
    void layoutView(){
        if(!canvas->snapshot.empty()){
            const auto lo=canvas->snapshot.front()->first,hi=canvas->snapshot.back()->end;
            const qint64 count=std::clamp<qint64>(qRound64(canvas->fs*span->currentData().toInt()/1000.),2,100000);
            canvas->start=center<0?qMax(lo,hi-count):qBound(lo,center-count/2,qMax(lo,hi-count));
            canvas->end=qMin(hi,canvas->start+count);
        }
        canvas->rebuild();labels();
    }
    overlay::Cutoffs spec() const {
        return {static_cast<overlay::Pass>(canvas->filter),canvas->fs/canvas->step(),cutLow->value(),cutHigh->value()};
    }
    void configureFilter(){
        ++revision;cache.reset();slotCache.reset();canvas->hz={};canvas->clearPick();
        signal->setRowVisible(cutRow,canvas->frequency());
        if(canvas->frequency()){
            auto cfg=spec();cutLow->setEnabled(cfg.hp());cutHigh->setEnabled(cfg.lp());
            cutHint->setText(cfg.valid()?(cfg.pass==overlay::Pass::OpenEphys?QStringLiteral("Open Ephys · 四极点带通"):QStringLiteral("二阶 Butterworth / 边")):
                QStringLiteral("截止频率须 ≤ %1 Hz，带通下限须小于上限").arg(cfg.fs*0.49,0,'g',6));
            if(cfg.valid() && !canvas->mode)cache=std::make_shared<overlay::HzPreview>(cfg);
        }
        if(canvas->mode && (!canvas->frequency() || spec().valid()))slotCache=std::make_shared<overlay::SlotPreview>(canvas->filter,spec());
        if(slotCache || cache)layoutView();
        present();
    }
    void present(){
        if((!slotCache && !cache) || desired.empty()){
            canvas->snapshot=desired;layoutView();return;
        }
        if(busy)return;
        if(std::any_of(canvas->hz.begin(),canvas->hz.end(),[](const auto &lane){return !lane.empty();}) && !canvas->snapshot.empty() && desired.back()==canvas->snapshot.back())return;
        busy=true;auto raw=desired;auto generation=revision;
        auto *watch=new QFutureWatcher<overlay::Lanes>(page);
        QObject::connect(watch,&QFutureWatcherBase::finished,page,[this,watch,raw,generation](){
            auto result=watch->result();watch->deleteLater();busy=false;
            if(generation==revision && (!pause->isChecked() || (!desired.empty() && raw.back()==desired.back()))){
                canvas->snapshot=raw;canvas->hz=std::move(result);layoutView();
            }
            if(generation!=revision || (!desired.empty() && raw.back()!=desired.back()))present();
        });
        watch->setFuture(QtConcurrent::run([worker=cache,split=slotCache,raw](){
            if(split)return split->update(raw);
            overlay::Lanes result;result[0]=worker->update(raw);return result;
        }));
    }
    void clearView(){
        desired.clear();canvas->hz={};++revision;cache.reset();slotCache.reset();
        canvas->candidates->clear();canvas->hits=0;
        canvas->snapshot.clear();canvas->start=0;canvas->end=1;center=-1;viewGaps=0;
        {QSignalBlocker block(pause);pause->setChecked(false);}
        setPlotTool(pause,PlotTool::Pause);configureFilter();
    }
    void refresh(){
        if(pause->isChecked())return;
        {QMutexLocker guard(&mutex);if(epoch!=hub->timelineEpoch() || history.empty())return;
            desired=history;viewGaps=gaps;}
        const double fs=qMax(1.,hub->sampleRate());
        if(canvas->fs!=fs){canvas->fs=fs;configureFilter();}
        else present();
    }
    void startReader(){
        if(queue || !hub->isRunning())return;
        canvas->fs=qMax(1.,hub->sampleRate());configureFilter();
        queue=std::make_shared<ThreadSafeQueue<QByteArray>>(256);stop=false;
        hub->addSubscriber(queue);
        reader=std::thread([this](){
            overlay::FirHistory fir;
            while(!stop){
                QByteArray bytes;StreamBlockInfo info;qint64 drop=0;
                if(!queue->pop(bytes,30,&drop,&info) || info.epoch!=hub->timelineEpoch())continue;
                auto chunks=overlay::decode(bytes,info,fir);
                QMutexLocker guard(&mutex);
                if(info.epoch!=hub->timelineEpoch())continue;
                if(epoch!=info.epoch){history.clear();gaps=0;epoch=info.epoch;}
                for(auto &chunk:chunks){
                    if(!history.empty())gaps+=qMax<qint64>(0,chunk->first-history.back()->end);
                    else gaps+=drop/kFrameBytes;
                    history.push_back(std::move(chunk));
                }
                while(history.size()>1 && (history.back()->end-history.front()->end>=100000 || history.size()>8192))history.pop_front();
            }
        });
        timer.start();
    }
    void detach(){
        if(!queue)return;
        timer.stop();hub->removeSubscriber(queue);stop=true;queue->wakeAll();reader.join();queue.reset();
        history.clear();gaps=0;clearView();
    }
};
RawOverlayPanel::RawOverlayPanel(SessionHub *hub,ChannelAddressState *channels,QWidget *parent)
    :QWidget(parent),d(std::make_unique<Impl>(this,hub,channels)){}
void RawOverlayPanel::setObservationGroup(ObservationGroup *group){
    d->shared=group;d->channels->setRowVisible(d->source,group!=nullptr);
    d->useGroup->setVisible(group!=nullptr);
    connect(group,&ObservationGroup::changed,this,[this](){d->applyGroup();});
    connect(group,&ObservationGroup::focused,this,[this](int id,bool tdm){
        if(tdm!=(d->canvas->mode!=0))return;
        const int trace=tdm?(id%4)*256+id/4:id;
        if(tdm && followsObservation(d->source) && d->canvas->selected[trace] && !d->canvas->visible(trace))
            d->slotGroup->setCurrentIndex(0);
        d->canvas->focusTrace=trace;
        d->canvas->rebuild();d->labels();
    });
    d->applyGroup();
}
void RawOverlayPanel::setTheme(const ThemePalette &p){
    auto *c=d->canvas;c->background=p.plotBg;c->gridColor=p.plotGrid;c->axisColor=p.plotAxis;c->waveColor=p.plotWave;c->rebuild();
}
RawOverlayPanel::~RawOverlayPanel(){d->detach();}
void RawOverlayPanel::onActivated(){d->startReader();}
void RawOverlayPanel::onDeactivated(){d->detach();}
}
