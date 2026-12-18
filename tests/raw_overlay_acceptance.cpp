#include "core/channel_address_state.h"
#include "service/session_hub.h"
#include "signal/overlay_slot_preview.h"
#include "core/tdm_context.h"
#include <QTableWidget>
#include <QDialog>
#include <QDialogButtonBox>
#include "ui/raw_overlay_panel.h"
#include "theme/theme_manager.h"
#include <QCheckBox>
#include <QButtonGroup>
#include <QPushButton>
#include <QPainter>
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QFontDatabase>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <stdexcept>
#include <cstdio>

using namespace ccv2;
namespace {
void check(bool ok,const char *why){if(!ok)throw std::runtime_error(why);}
template<class F> bool spin(F ready,int timeout=5000){
    QElapsedTimer t;t.start();
    do{QApplication::processEvents();if(ready())return true;QThread::msleep(1);}while(t.elapsed()<timeout);
    return false;
}
constexpr int fs=74400,nFrames=fs*3,peak=201535,channel=207;
QByteArray fixture(){
    QByteArray raw(qsizetype(nFrames)*512,Qt::Uninitialized);
    char *p=raw.data();
    for(int f=0;f<nFrames;++f){
        const quint32 tag=0xa5d00000u|f;
        for(int ch=0;ch<256;++ch){
            const int t=(f+ch*79)%2400;
            const int v=(ch==channel && f==peak)?4000:800+ch*3+std::abs(t-1200)/4;
            qToLittleEndian<quint16>(v|(((tag>>(4*(ch%8)))&15)<<12),p);
            p+=2;
        }
    }
    return raw;
}
struct Paints : QObject {
    int n=0;
    bool eventFilter(QObject *,QEvent *e) override {if(e->type()==QEvent::Paint)++n;return false;}
};
void frequencyResponse(){
    using namespace overlay;
    constexpr int sr=16000,n=8000;
    constexpr double pi=3.141592653589793;
    const int tones[]={20,500,5000};
    FirHistory fir;History history;
    for(int pos=0;pos<n;pos+=250){
        QByteArray bytes(250*kFrameBytes,0);StreamBlockInfo info;
        for(int i=0;i<250;++i){
            info.frameIndices.push_back(pos+i);
            for(int c=0;c<3;++c)qToLittleEndian<quint32>(qRound(2000+800*std::sin(2*pi*tones[c]*(pos+i)/sr)),bytes.data()+i*kFrameBytes+4*c);
        }
        auto blocks=decode(bytes,info,fir);history.push_back(blocks.front());
    }
    check(!Cutoffs{Pass::Band,sr,1000,500}.valid() && !Cutoffs{Pass::Low,sr,10,sr/2}.valid(),"invalid Hz ranges");
    for(auto mode:{Pass::Low,Pass::High,Pass::Band}){
        Cutoffs cfg{mode,sr,100,1500};HzPreview cache(cfg);
        History partial(history.begin(),history.begin()+16);auto prior=cache.update(partial);
        auto full=cache.update(history);check(prior.back()==full[15],"filter state reused across refresh");
        double sum[3]{},gain[3]{};
        for(const auto &b:full)for(auto f=std::max<qint64>(b->first,n/2);f<b->end;++f)
            for(int c=0;c<3;++c){
                const double y=b->samples[0][f-b->first][c]-(cfg.hp()?0.:2000.);
                sum[c]+=y*y;
            }
        for(int c=0;c<3;++c)gain[c]=std::sqrt(2*sum[c]/(n/2))/800.;
        check(cfg.hp()?gain[0]<0.05:gain[0]>0.98,"20 Hz gain");
        check(gain[1]>0.98 && gain[1]<1.01,"500 Hz gain");
        check(cfg.lp()?gain[2]<0.06:gain[2]>0.98,"5 kHz gain");
        auto range=bins(full,n/2,n,1);
        if(cfg.hp())check(range.front().low[1]<-700 && range.front().high[1]>700,"signed passband extrema");
        StreamBlockInfo gap;gap.frameIndices={n+10};QByteArray dc(kFrameBytes,0);
        qToLittleEndian<quint32>(3000,dc.data());auto extended=history;extended.push_back(decode(dc,gap,fir).front());
        check(std::abs(cache.update(extended).back()->samples[0][0][0]-(cfg.hp()?0.:3000.))<0.001,"gap steady state");
        std::printf("Mode %d measured gain at 20/500/5000 Hz: %.4f %.4f %.4f\n",int(mode),gain[0],gain[1],gain[2]);
    }
}
void slotSignals(){
    using namespace overlay;
    History history;FirHistory rawState;constexpr int count=16000;
    const int tones[]={20,500,5000,0};constexpr double slotFs=16000;
    for(int i=0;i<count;i+=125){
        QByteArray data(125*kFrameBytes,Qt::Uninitialized);StreamBlockInfo info;
        for(int j=0;j<125;++j){
            const auto f=i+j+3;info.frameIndices.push_back(f);const int s=f%4;
            for(int c=0;c<256;++c){
                const int value=500+s*700+c+(c==207?qRound(200*std::sin(2*3.141592653589793*tones[s]*(f/4)/slotFs)):0);
                qToLittleEndian<quint32>(value,data.data()+j*kFrameBytes+4*c);
            }
        }
        history.push_back(decode(data,info,rawState).front());
    }
    for(int mode:{0,3,4,5}){
        Cutoffs cfg{static_cast<Pass>(mode),slotFs,100,1500};SlotPreview worker(mode,cfg);
        History half(history.begin(),history.begin()+60);worker.update(half);
        auto lanes=worker.update(history);
        for(int s=0;s<4;++s){
            double sum=0;int n=0;
            for(auto &chunk:lanes[s])for(auto i=chunk->first;i<chunk->end;++i){
                const auto &row=chunk->samples[0][i-chunk->first];
                for(int c=0;c<256;++c)if(c!=207)
                    check(std::abs(row[c]-((mode==4||mode==5)?0:500+s*700+c))<0.002,"split ADC/slot cross-talk");
                if(i>=800 && i<4000){
                    double y=row[207]-((mode==4||mode==5)?0:707+s*700);
                    sum+=y*y;++n;
                }
            }
            double gain=std::sqrt(2*sum/n)/200;
            const bool pass=s!=3 && !(s==0&&(mode==4||mode==5)) && !(s==2&&(mode==3||mode==5));
            check(pass?(gain>0.98 && gain<1.01):gain<0.06,"split frequency response at Fs/4");
        }
    }
}
void boundaries(){
    StreamBlockInfo info;info.frameIndices={29,30,31,37,38};
    QByteArray data(5*kFrameBytes,0);
    qToLittleEndian<quint32>(0xfffabcu,data.data()+2*kFrameBytes+255*4);
    overlay::FirHistory fir;auto history=overlay::decode(data,info,fir);
    for(int k:{1,2}){
        auto b=overlay::bins(history,29,39,80,k);
        check(b[2].high[255]==0xabc && b[3].high[255]==0,"FIR sum and reset at gap");
    }
    StreamBlockInfo same; same.frameIndices={39,40};QByteArray tail(2*kFrameBytes,0);
    qToLittleEndian<quint32>(4095,tail.data()+4*255);
    auto more=overlay::decode(tail,same,fir);
    check(more.front()->samples[1][1][255]==4095,"FIR cross block");
    same.epoch++;same.frameIndices={41,42};auto reset=overlay::decode(tail,same,fir);
    check(reset.front()->samples[2][0][255]==65520,"FIR epoch reset and full scale");
    const auto wide=overlay::bins(history,0,100,1),detail=overlay::bins(history,30,38,100);
    check(wide.size()==2 && wide[0].last==31 && wide[1].first==37 && wide[0].high[255]==0xabc,"gap/extrema");
    check(detail.size()==3 && detail[1].first==31 && detail[1].low[255]==0xabc,"sample resolution");
}
}
static int runOverlayCase(bool tdm){
    try{
        if(!tdm){frequencyResponse();boundaries();slotSignals();}QTemporaryDir out;check(out.isValid(),"temporary folder");
        const auto fontId=QFontDatabase::addApplicationFont(qEnvironmentVariable("WINDIR")+"/Fonts/msyh.ttc");
        const auto fonts=QFontDatabase::applicationFontFamilies(fontId);
        if(!fonts.isEmpty())QApplication::setFont(QFont(fonts.first(),10));
        QTcpServer ctrl,data;check(ctrl.listen(QHostAddress::LocalHost)&&data.listen(QHostAddress::LocalHost),"localhost");
        SessionHub hub;ChannelAddressState channels;
        hub.setPhaseEvidenceRoot(out.filePath("evidence"));hub.tdmContext()->setEnabled(tdm);
        ThemeManager theme;theme.apply("dark");
        RawOverlayPanel page(&hub,&channels);page.setTheme(theme.currentPalette());page.resize(1180,650);page.show();
        auto *canvas=page.findChild<QWidget*>("rawOverlayCanvas");
        auto *controls=page.findChild<QScrollArea*>("rawOverlayControls");
        check(controls && canvas && spin([&](){return controls->geometry().right()<canvas->geometry().left();},500),
              "overlay controls sit to the left of the plot");
        auto *status=page.findChild<QLabel*>("rawOverlayStatus");
        auto *hold=page.findChild<QPushButton*>("rawOverlayFreeze");
        auto *span=page.findChild<QComboBox*>("rawOverlaySpan");
        auto *pick=page.findChild<QMenu*>("rawOverlayCandidates");
        auto *pins=page.findChild<QPushButton*>("rawOverlayPins");
        auto *rate=page.findChild<QComboBox*>("rawOverlayRate"),*filter=page.findChild<QComboBox*>("rawOverlayFilter");
        auto *line=page.findChild<QComboBox*>("rawOverlayLine");auto *fit=page.findChild<QCheckBox*>("rawOverlayAutoY");
        check(pins && rate && filter && line && fit,"new overlay controls");
        auto *modes=page.findChild<QButtonGroup*>("rawOverlayModes");
        auto *groups=page.findChild<QComboBox*>("rawOverlaySlots");
        check(modes && groups && modes->button(0)->isEnabled() && modes->button(1)->isEnabled(),"manual display modes available");
        check(modes->checkedId()==int(tdm) && groups->isVisible()==tdm,"initial display mode");
        rate->setCurrentIndex(rate->findData(tdm?5:10));filter->setCurrentIndex(2);fit->setChecked(true);
        auto *lo=page.findChild<QDoubleSpinBox*>("rawOverlayLow"),*hi=page.findChild<QDoubleSpinBox*>("rawOverlayHigh");
        auto *ref=page.findChild<QDoubleSpinBox*>("rawOverlayVref");
        auto *unit=page.findChild<QComboBox*>("rawOverlayUnit");
        check(canvas && status && hold && span && pick && lo && hi && ref && unit,"controls");
        check(ref->value()==1.8 && lo->value()==0 && hi->value()==1.8 && unit->currentText()=="V","default Vref/voltage range");
        Paints paints;canvas->installEventFilter(&paints);
        const auto input=fixture();
        check(hub.setLiveWordBytes(2,true) && hub.start("127.0.0.1",ctrl.serverPort(),data.serverPort(),"ctre",fs),"start");
        check(spin([&](){return data.hasPendingConnections() && hub.isConnected();}),"connect");
        auto *socket=data.nextPendingConnection();
        check(hub.startRecording(out.path(),"capture"),"recording");
        page.onActivated();
        auto *lower=page.findChild<QDoubleSpinBox*>("rawOverlayCutLow"),*upper=page.findChild<QDoubleSpinBox*>("rawOverlayCutHigh");
        check(lower && upper,"cutoff controls");filter->setCurrentIndex(int(tdm?overlay::Pass::OpenEphys:overlay::Pass::Band));
        lower->setValue(5);upper->setValue(2000);
        check(lower->isEnabled() && upper->isEnabled(),"band has two editable edges");
        qint64 sent=0;QElapsedTimer wall;wall.start();const int initial=paints.n;
        bool clickedLive=false,advanced=false;QString clickStatus;
        check(spin([&](){
            const auto due=qMin<qint64>(input.size(),(wall.elapsed()*fs/1000)*512);
            if(sent<due && socket->bytesToWrite()<1024*1024){
                const auto n=qMin<qint64>(due-sent,512*1024);
                check(socket->write(input.constData()+sent,n)==n,"send");sent+=n;
            }
            if(!clickedLive && wall.elapsed()>600 && status->text().contains(QStringLiteral("源帧"))){
                const QPoint p=canvas->rect().center();
                QMouseEvent ev(QEvent::MouseButtonPress,QPointF(p),QPointF(canvas->mapToGlobal(p)),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
                QApplication::sendEvent(canvas,&ev);
                check(!hold->isChecked(),"click froze live plot");
                auto *menu=pick;
                for(int pct=20;menu->actions().size()<3 && pct<=80;pct+=5){
                    const QPoint q(p.x(),canvas->height()*pct/100);
                    QMouseEvent hit(QEvent::MouseButtonPress,QPointF(q),QPointF(canvas->mapToGlobal(q)),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
                    QApplication::sendEvent(canvas,&hit);
                }
                int n=0;for(auto *a:menu->actions())if(a->isCheckable()){
                    if(!a->isChecked())a->trigger();if(++n==2)break;
                }
                menu->hide();
                check(n==2 && pins->isEnabled() && !hold->isChecked(),"could not highlight two live traces");
                clickedLive=true;clickStatus=status->text();
            } else if(clickedLive && status->text()!=clickStatus) advanced=true;
            return hub.recordedBytes()==input.size() && status->text().contains(QString::number(nFrames-1));
        },9000),"timed stream/last frame visible");
        const int paintCount=paints.n-initial;const auto elapsed=wall.elapsed();
        check(paintCount>=(tdm?6:10) && elapsed<5500,"display refresh/throughput");
        check(hub.statistics().ingressDroppedFrames==0 && hub.statistics().subscriberDroppedFrames==0,"dropped frames");
        check(clickedLive && advanced,"source timeline did not advance with two highlights");
        QMetaObject::invokeMethod(pins->menu(),"aboutToShow");
        pins->menu()->actions().first()->trigger();check(!pins->isEnabled() && !hold->isChecked(),"clear live highlights");
        hold->setChecked(true);filter->setCurrentIndex(0);fit->setChecked(false);
        auto rightClick=[&](QPoint at){
            QMouseEvent e(QEvent::MouseButtonPress,QPointF(at),QPointF(canvas->mapToGlobal(at)),Qt::RightButton,Qt::RightButton,Qt::NoModifier);
            QApplication::sendEvent(canvas,&e);
        };
        auto restoreHidden=[&](int id){
            bool unchecked=false;
            QTimer::singleShot(0,[&](){
                auto *dlg=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!dlg)return;
                auto *grid=dlg->findChild<QTableWidget*>();
                auto *item=grid->item(tdm?id%256:id/16,tdm?id/256:id%16);
                unchecked=item && item->checkState()==Qt::Unchecked;
                if(item)item->setCheckState(Qt::Checked);
                dlg->accept();
            });
            page.findChild<QPushButton*>("rawOverlaySelect")->click();
            check(unchecked,"hidden trace is unchecked and can be restored");
        };
        if(tdm){
            auto *choose=page.findChild<QPushButton*>("rawOverlaySelect");
            check(choose && choose->text().contains("1024/1024") && status->text().contains("18600 Hz"),"all four slots");
            check(controls->isAncestorOf(choose) && controls->isAncestorOf(hold) &&
                  controls->isAncestorOf(pins),"overlay actions are in the left sidebar");
            page.resize(820,420);
            check(spin([&](){return page.height()==420 && controls->verticalScrollBar()->maximum()>0;},500),
                  "overlay controls scroll at compact size");
            page.resize(1180,650);QApplication::processEvents();
            auto selection=[&](bool all){
                QTimer::singleShot(10,[all](){
                    auto *dlg=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!dlg)return;
                    auto *grid=dlg->findChild<QTableWidget*>();auto *box=dlg->findChild<QDialogButtonBox*>();
                    for(auto *b:box->buttons())if(b->text()==(all?QStringLiteral("全选"):QStringLiteral("清空"))){b->click();break;}
                    if(!all){grid->item(207,3)->setCheckState(Qt::Checked);grid->item(13,1)->setCheckState(Qt::Checked);}
                    dlg->accept();
                });choose->click();
            };
            selection(false);check(choose->text().contains("(2/1024)"),"arbitrary split selection");
            groups->setCurrentIndex(1);check(choose->text().contains("(0/512)"),"even pair");
            groups->setCurrentIndex(2);check(choose->text().contains("(2/512)"),"odd pair");
            groups->setCurrentIndex(0);selection(true);check(choose->text().contains("1024/1024"),"select all slots");
            filter->setCurrentIndex(5);lower->setValue(100);upper->setValue(10000);
            auto hint=page.findChildren<QLabel*>();
            check(std::any_of(hint.begin(),hint.end(),[](auto *l){return l->isVisible() && l->text().contains("9114");}),"per-slot cutoff limit");
            upper->setValue(3000);fit->setChecked(true);
            const auto before=canvas->grab().toImage();
            check(spin([&](){return canvas->grab().toImage()!=before;},6000),"finished frozen slot filtering");
            const auto plot=canvas->rect().adjusted(64,22,-18,-42);
            const QPoint tip(plot.left()+qRound(double(peak-(nFrames-fs))*(plot.width()-1)/(fs-1)),
                             plot.top()+plot.height()/4);
            auto clickAt=[&](QPoint p){
                QMouseEvent e(QEvent::MouseButtonPress,QPointF(p),QPointF(canvas->mapToGlobal(p)),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
                QApplication::sendEvent(canvas,&e);
            };
            clickAt(tip);check(pick->actions().size()==2 && pick->actions().last()->data().toInt()==3*256+207 && pins->isEnabled(),"TDM spike belongs to ADC207 slot3");
            QMetaObject::invokeMethod(pins->menu(),"aboutToShow");pins->menu()->actions().first()->trigger();
            check(!pins->isEnabled(),"TDM clear");clickAt(tip);check(pins->isEnabled(),"TDM repick after clear");
            const auto folder=qEnvironmentVariable("RAW_OVERLAY_SCREENSHOTS");
            if(!folder.isEmpty()){
                QPixmap img(page.size());img.fill(theme.currentPalette().appBg);QPainter p(&img);page.render(&p);p.end();
                check(img.save(QDir(folder).filePath("tdm-all.png")),"slot screenshot");
            }
            rightClick(tip);
            check(!pins->isEnabled() && choose->text().contains("1023/1024"),"right click hides only one ADC/slot");
            rightClick(tip);check(choose->text().contains("1023/1024"),"right click without highlighted hit is inert");
            groups->setCurrentIndex(1);check(choose->text().contains("512/512"),"other slots unaffected");
            groups->setCurrentIndex(2);check(choose->text().contains("511/512"),"hidden choice follows slot identity");
            restoreHidden(3*256+207);check(choose->text().contains("512/512"),"restore TDM trace");
            modes->button(0)->click();check(filter->currentIndex()==0 && !filter->isEnabled(),"interleaved raw remains");
        }else{
        check(lo->isEnabled() && rate->currentData()==10,"manual ranges restored");
        const QRect r=canvas->rect().adjusted(64,22,-18,-42);
        const int x=r.left()+qRound(double(peak-(nFrames-fs))*(r.width()-1)/(fs-1));
        const QPoint point(x,r.top()+qRound(r.height()*0.09));
        lo->setValue(0.9);hi->setValue(1.62);
        unit->setCurrentIndex(1);
        check(lo->value()==0.5 && hi->value()==0.9,"physical range conversion to FS");
        ref->setValue(2.0);unit->setCurrentIndex(0);
        check(lo->value()==1.0 && hi->value()==1.8,"reference rescale");
        // All background traces lie below this window; clipping must not pile them onto its bottom edge.
        const auto clipped=canvas->grab().toImage();const int probe=r.left()+r.width()/3;
        check(clipped.pixelColor(probe,r.bottom())==clipped.pixelColor(probe,r.bottom()-2),"clipped background smeared onto axis");
        ref->setValue(1.8);lo->setValue(0);hi->setValue(1.8);
        QMouseEvent click(QEvent::MouseButtonPress,QPointF(point),QPointF(canvas->mapToGlobal(point)),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(canvas,&click);
        auto actions=pick->actions();
        check(actions.size()==2 && actions.last()->text().contains("4000") && status->text().contains(QStringLiteral("高亮 207")),"single-frame spike pick");
        const QPoint center(x,r.top()+qRound((1.0-1320./4096)*(r.height()-1)));
        QMouseEvent overlap(QEvent::MouseButtonPress,QPointF(center),QPointF(canvas->mapToGlobal(center)),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(canvas,&overlap);auto others=pick->actions();QAction *other=nullptr;
        for(auto *a:others)if(a->isCheckable() && a->data().toInt()!=207 && !a->isChecked()){other=a;break;}
        check(other && pick->isVisible(),"overlap popup at plot");
        const int otherId=other->data().toInt();
        auto acceptCandidate=[&](QAction *a){
            pick->setActiveAction(a);
            QKeyEvent enter(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);
            QApplication::sendEvent(pick,&enter);
            check(!pick->isVisible(),"candidate selection closes popup");
        };
        acceptCandidate(other);
        int partner=-1;
        for(auto *a:others)if(a->isCheckable() && a->data().toInt()!=otherId && a->data().toInt()!=207){
            partner=a->data().toInt();a->trigger();break;
        }
        check(partner>=0,"second highlighted trace at same pixel");
        rightClick(center);
        auto *hideMenu=page.findChild<QMenu*>("rawOverlayHideMenu");
        check(hideMenu && hideMenu->isVisible() && hideMenu->actions().size()==3,"overlap lists only the two highlighted traces");
        QAction *hideOther=nullptr;
        for(auto *a:hideMenu->actions())if(a->data().isValid() && a->data().toInt()==otherId)hideOther=a;
        check(hideOther,"target available in hide menu");hideMenu->setActiveAction(hideOther);
        QKeyEvent confirmHide(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);QApplication::sendEvent(hideMenu,&confirmHide);
        check(page.findChild<QPushButton*>("rawOverlaySelect")->text().contains("255/256") && pins->text().endsWith("2"),"hide chosen overlap only");
        QMetaObject::invokeMethod(pins->menu(),"aboutToShow");
        for(auto *a:pins->menu()->actions())if(a->text()==QStringLiteral("ADC %1").arg(partner)){a->trigger();break;}
        restoreHidden(otherId);
        QApplication::sendEvent(canvas,&overlap);QAction *restored=nullptr;
        for(auto *a:pick->actions())if(a->isCheckable() && a->data().toInt()==otherId)restored=a;
        check(restored && !restored->isChecked(),"restored line is visible and not pinned");acceptCandidate(restored);
        QMetaObject::invokeMethod(pins->menu(),"aboutToShow");
        check(pins->menu()->actions().size()>=4,"two pins available independent of last hit");
        for(auto *a:pins->menu()->actions())if(a->text()=="ADC 207"){a->trigger();break;}
        check(!status->text().endsWith("207"),"unpin individually");
        pins->menu()->actions().first()->trigger();check(!pins->isEnabled(),"clear all pins");
        QApplication::sendEvent(canvas,&overlap);QAction *again=nullptr;
        for(auto *a:pick->actions())if(a->isCheckable() && a->data().toInt()==otherId)again=a;
        check(again && !again->isChecked() && pick->isVisible(),"same position after clear: fresh candidates");
        acceptCandidate(again);check(pins->isEnabled(),"same channel repinned from popup");
        QMetaObject::invokeMethod(pins->menu(),"aboutToShow");pins->menu()->actions().first()->trigger();
        QApplication::sendEvent(canvas,&click);check(pins->isEnabled(),"repin");
        QApplication::sendEvent(canvas,&click);check(!pins->isEnabled(),"unique hit toggles off");
        QApplication::sendEvent(canvas,&click);
        const auto screenshots=qEnvironmentVariable("RAW_OVERLAY_SCREENSHOTS");
        auto screenshot=[&](const QString &name){
            if(screenshots.isEmpty())return;
            QPixmap image(page.size());image.fill(theme.currentPalette().appBg);
            QPainter p(&image);page.render(&p);p.end();check(image.save(QDir(screenshots).filePath(name)),"save screenshot");
        };
        screenshot("overview.png");
        QWheelEvent wheel(QPointF(point),QPointF(canvas->mapToGlobal(point)),QPoint(),QPoint(0,120),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
        QApplication::sendEvent(canvas,&wheel);
        span->setCurrentIndex(0);
        const auto m=QRegularExpression(QStringLiteral("源帧 (\\d+)–(\\d+)")).match(status->text());
        check(m.hasMatch(),"zoom source bounds");
        const auto first=m.captured(1).toLongLong(),last=m.captured(2).toLongLong();
        check(first<=peak && peak<=last && last-first<80,"zoom contains spike at sample resolution");
        QApplication::processEvents();
        const QRect detail=canvas->rect().adjusted(64,22,-18,-42);
        const QPoint tip(detail.left()+qRound(double(peak-first)*(detail.width()-1)/(last-first)),
                         detail.top()+qRound((1.0-4000./4096)*(detail.height()-1)));
        const auto linear=canvas->grab().toImage();line->setCurrentIndex(1);
        const auto held=canvas->grab().toImage();
        check(linear.copy(QRect(tip.x()-8,detail.top(),8,detail.height()))!=held.copy(QRect(tip.x()-8,detail.top(),8,detail.height())),"hold differs from linear before the spike");
        line->setCurrentIndex(0);
        const double prevCode=800+channel*3+std::abs((peak-1+channel*79)%2400-1200)/4;
        const int midX=tip.x()-qRound(0.5*(detail.width()-1)/(last-first));
        const QPoint mid(midX,detail.top()+qRound((1.-(prevCode+4000.)/8192.)*(detail.height()-1)));
        QMouseEvent slope(QEvent::MouseButtonPress,QPointF(mid),QPointF(canvas->mapToGlobal(mid)),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(canvas,&slope);
        check(pick->actions().size()==2 && pick->actions().last()->data().toInt()==207,"pick sloping segment");
        QApplication::processEvents();
        const QRect settled=canvas->rect().adjusted(64,22,-18,-42);
        const QPoint sample(settled.left()+qRound(double(peak-first)*(settled.width()-1)/(last-first)),
                            settled.top()+qRound((1.0-4000./4096)*(settled.height()-1)));
        QMouseEvent tipClick(QEvent::MouseButtonPress,QPointF(sample),QPointF(canvas->mapToGlobal(sample)),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(canvas,&tipClick);
        actions=pick->actions();
        check(actions.size()==2 && actions.first()->text().contains(QStringLiteral("帧 %1 至 %1").arg(peak))
              && actions.last()->text().contains("[4000, 4000]") && actions.last()->text().contains("1.7578"),"zoom exact frame, code and voltage");
        screenshot("detail.png");
        filter->setCurrentIndex(int(overlay::Pass::Low));
        check(!lower->isEnabled() && upper->isEnabled(),"lowpass UI");
        filter->setCurrentIndex(int(overlay::Pass::High));check(lower->isEnabled() && !upper->isEnabled(),"highpass UI");
        filter->setCurrentIndex(int(overlay::Pass::Band));lower->setValue(2500);
        auto hints=page.findChildren<QLabel*>();
        check(std::any_of(hints.begin(),hints.end(),[](QLabel *l){return l->isVisible() && l->text().contains(QStringLiteral("下限须小于上限"));}),"invalid band visibly rejected");
        lower->setValue(300);upper->setValue(3000);fit->setChecked(true);
        // A frozen window must be re-filtered without needing a further input frame.
        const auto waiting=canvas->grab().toImage();
        check(spin([&](){return canvas->grab().toImage()!=waiting;},4000),"frozen bandpass rendered");
        screenshot("bandpass.png");
        }
        hub.stopRecording();page.onDeactivated();hub.stop();
        QFile recorded(out.filePath("capture/ADC_DATA.bin"));
        check(recorded.open(QIODevice::ReadOnly) && recorded.size()==input.size(),"disk size");
        QCryptographicHash hash(QCryptographicHash::Sha256);check(hash.addData(&recorded),"disk read");
        check(hash.result()==QCryptographicHash::hash(input,QCryptographicHash::Sha256),"disk SHA mismatch");
        check(recorded.seek(qint64(peak)*512+channel*2) && (qFromLittleEndian<quint16>(recorded.read(2).constData())&4095)==4000,"disk spike");
        std::printf("PASS: %d displayed traces / %d source fps, %d frames, %d paints in %lld ms; CH207 frame %d code 4000; disk %lld bytes SHA256 %s\n",
            tdm?1024:256,fs,nFrames,paintCount,(long long)elapsed,peak,(long long)recorded.size(),hash.result().toHex().constData());
        return 0;
    }catch(const std::exception &ex){std::fprintf(stderr,"FAIL overlay: %s\n",ex.what());return 1;}
}
static int bareReplayMode(){
    try{
        QTemporaryDir dir;check(dir.isValid(),"bare replay directory");
        const int frames=8192;
        QByteArray data(frames*kFrameBytes,Qt::Uninitialized);
        for(int f=0;f<frames;++f)for(int c=0;c<256;++c)
            qToLittleEndian<quint32>((f<<12)|(400+700*(f%4)+c),data.data()+f*kFrameBytes+c*4);
        QFile raw(dir.filePath("released_tdm.bin"));
        check(raw.open(QIODevice::WriteOnly) && raw.write(data)==data.size(),"write bare replay fixture");raw.close();
        SessionHub hub;ChannelAddressState channels;
        RawOverlayPanel page(&hub,&channels);page.resize(1100,650);page.show();
        check(!hub.tdmContext()->enabled() && hub.startReplay(raw.fileName(),4096),"bare replay without global TDM");
        page.onActivated();hub.replayTogglePlay();
        check(spin([&](){return hub.currentFrameIndex()>400;}),"replay progress");hub.replayPause();
        auto *buttons=page.findChild<QButtonGroup*>("rawOverlayModes");
        auto *groups=page.findChild<QComboBox*>("rawOverlaySlots");
        auto *choose=page.findChild<QPushButton*>("rawOverlaySelect");
        auto *status=page.findChild<QLabel*>("rawOverlayStatus");
        check(buttons && groups && choose && status && spin([&](){return status->text().contains(QStringLiteral("源帧"));}),"paused frame available");
        const auto pos=hub.currentFrameIndex(),epoch=static_cast<qint64>(hub.timelineEpoch());
        auto click=[&](int id){
            auto *b=buttons->button(id);check(b->isVisible() && b->isEnabled(),"visible active mode button");
            const QPoint at=b->rect().center();
            for(auto event:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}){
                QMouseEvent e(event,QPointF(at),QPointF(b->mapToGlobal(at)),Qt::LeftButton,
                              event==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
                QApplication::sendEvent(b,&e);
            }
            check(buttons->checkedId()==id,"mouse selected display mode");
        };
        click(1);check(groups->isVisible() && choose->text().contains("1024/1024") && status->text().contains("1024 Hz"),"TDM all at quarter rate");
        groups->setCurrentIndex(1);check(choose->text().contains("512/512"),"TDM 0/2");
        groups->setCurrentIndex(2);check(choose->text().contains("512/512"),"TDM 1/3");
        click(0);check(!groups->isVisible() && choose->text().contains("256/256"),"direct");
        click(1);check(groups->currentIndex()==2 && choose->text().contains("512/512"),"remember slot pair");
        check(hub.state()==SessionHub::State::ReplayPaused && hub.currentFrameIndex()==pos &&
              static_cast<qint64>(hub.timelineEpoch())==epoch && !hub.tdmContext()->enabled(),"view switch leaves session and position alone");
        hub.replayTogglePlay();check(spin([&](){return hub.currentFrameIndex()>pos+256;}),"resume in TDM");
        page.onDeactivated();hub.stop();
        check(raw.open(QIODevice::ReadOnly) && raw.readAll()==data,"input BIN untouched");
        std::puts("PASS: bare BIN, paused mouse switch Direct/TDM and slot pairs, resume, unchanged source and global mode");
        return 0;
    }catch(const std::exception &ex){std::fprintf(stderr,"FAIL bare replay: %s\n",ex.what());return 1;}
}
int rawOverlayAcceptance(){return runOverlayCase(false) || runOverlayCase(true) || bareReplayMode();}
