#include <QtWidgets>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include "core/constants.h"
#include "core/tdm_context.h"
#include "io/session_recorder.h"
#include "service/session_hub.h"
#include "theme/theme_manager.h"
#include "ui/channel_presentation.h"
#define private public
#include "ui/command_center_main_window.h"
#include "ui/realtime_plot_panel.h"
#include "ui/waveform_widget.h"
#include "ui/spike_panel.h"
#include "ui/spi_control_panel.h"
#include "ui/widgets/activity_map_view.h"
#include "ui/widgets/channel_bar.h"
#include "ui/widgets/observation_window.h"
#include "ui/widgets/session_toolbar.h"
#include "ui/widgets/stack_waveform_view.h"
#include "ui/widgets/sweep_waveform_view.h"
#include "ui/widgets/top_status_bar.h"
#undef private

using namespace ccv2;
namespace {
void require(bool ok,const char *why){if(!ok)throw std::runtime_error(why);}
template<class F> void waitUntil(F ready,const char *why){
    QElapsedTimer clock;clock.start();
    do{QApplication::processEvents(QEventLoop::AllEvents,10);if(ready())return;QThread::msleep(2);}while(clock.elapsed()<6000);
    throw std::runtime_error(why);
}
void tab(QWidget &w,const QString &name){
    for(auto *b:w.findChildren<QPushButton*>())if(b->text()==name){b->click();return;}
    throw std::runtime_error("page not found");
}
QVector<ObservationChannel> lanes(){
    QVector<ObservationChannel> out{{17,3},{40,0},{75,1},{112,2}};
    for(int i=0;out.size()<33;++i){
        const int adc=(i*13+5)%256;
        if(std::none_of(out.begin(),out.end(),[adc](auto ch){return ch.adc==adc;}))out.append({adc,i%4});
    }
    return out;
}
void saveView(QWidget *view,const QString &name){
    const auto dir=qEnvironmentVariable("NL_MONITOR_SCREENSHOT_DIR");
    if(!dir.isEmpty())require(view->grab().save(QDir(dir).filePath(name+".png")),"save native screenshot");
}
void clickItem(QTreeWidget *list,int row){
    auto *item=list->topLevelItem(row);require(item,"pin list row");
    list->scrollToItem(item);const auto pos=list->visualItemRect(item).center();
    QMouseEvent down(QEvent::MouseButtonPress,pos,list->viewport()->mapToGlobal(pos),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QMouseEvent up(QEvent::MouseButtonRelease,pos,list->viewport()->mapToGlobal(pos),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(list->viewport(),&down);QApplication::sendEvent(list->viewport(),&up);
}
void plotBoundaryChecks(){
    StackWaveformView plot;
    plot.resize(800,400);plot.setTimeWindow(10000,20000);plot.setFixedYRange(0,1.8);
    StackWaveformView::Trace t;t.channel={17,3};t.focused=true;t.data.fill(.3,10000);
    t.data[4321]=1.5;
    for(int i=5500;i<5900;++i)t.data[i]=std::numeric_limits<double>::quiet_NaN();
    plot.setTraces({t});
    auto pm=plot.grab();auto im=pm.toImage();const auto rect=plot.bandPlot(0);
    const auto ink=channelSignalColor(t.channel,QColor(plot.m_theme["plotBg"]));
    auto marked=[&](double i,double volts,int radius){
        const auto pt=QPointF(rect.left()+i/9999.*rect.width(),rect.bottom()-volts/1.8*rect.height())*pm.devicePixelRatio();
        for(int y=qRound(pt.y())-radius;y<=qRound(pt.y())+radius;++y)
            for(int x=qRound(pt.x())-radius;x<=qRound(pt.x())+radius;++x){
                if(!im.valid(x,y))continue;
                const auto c=im.pixelColor(x,y);
                if(qAbs(c.red()-ink.red())<32 && qAbs(c.green()-ink.green())<32 && qAbs(c.blue()-ink.blue())<32)return true;
            }
        return false;
    };
    require(marked(4321,1.35,3),"isolated sub-pixel peak visible at correct time");
    require(!marked(5700,.3,2),"no line through missing samples");
    t.data.fill(.3,500);plot.setTraces({t});pm=plot.grab();im=pm.toImage();
    require(marked(220,.3,2) && !marked(5700,.3,2),"partial buffer does not stretch across the time window");
}
}

void monitorLayoutWorkflow(CommandCenterMainWindow &w,const QString &out,QByteArray frames){
    plotBoundaryChecks();
    auto *hub=w.m_sessionHub;auto *rt=w.m_pageRt;auto *group=w.findChild<ObservationGroup*>();
    auto *bar=w.m_channelBar;auto *map=w.findChild<ActivityMapView*>();
    auto *pane=rt->findChild<QScrollArea*>("realtimeSidePanel");
    const auto ids=lanes();
    const int origin=5,nframes=frames.size()/kFrameBytes;
    constexpr double fs=20000, tau=6.283185307179586;
    for(int i=0;i<nframes;++i){
        const int f=origin+i;
        for(int k=1;k<4;++k)if(f%4==ids[k].slot){
            const double t=f/fs;
            const double v=k==1?std::sin(tau*13*t):k==2?(2./3.141592653589793)*std::asin(std::sin(tau*21*t)):
                (.58+.38*std::sin(tau*5*t))*std::sin(tau*54*t);
            const int code=1850+120*k+qRound(610*v);
            qToLittleEndian<quint32>((quint32(f)<<12)|code,frames.data()+i*kFrameBytes+ids[k].adc*4);
        }
    }
    SessionRecorder writer;SessionMetadata md;md.frameOrigin=origin;md.sampleRate=fs;
    md.tdmKnown=true;md.tdmEnabled=true;md.tdmEvenFirst=false;
    const auto path=writer.start(out,"monitor_cal",0,md);
    require(!path.isEmpty() && writer.write(frames) && writer.stop(true,"user_stop",0,0),"monitor fixture");
    tab(w,QStringLiteral("实时波形"));tab(w,QStringLiteral("通道总览"));
    w.m_sessionToolbar->replayLoadRequested(path);
    require(hub->isReplaying() && w.m_statusBar->m_fileSource->isVisible() && !w.m_pageSpi->isEnabled(),"explicit, read-only file source");
    require(pane && !pane->isVisible() && !rt->m_settingsButton->isChecked(),"collapsed settings by default");
    group->setChannels(ids.mid(0,32));group->focus(ids[0],true);
    // The paused file cursor, trace worker, and 10 Hz map publisher are separate.
    // Observe delivery boundaries so we compare only the final published window.
    QObject progress;
    qint64 delivered=0,windowStart=0,metricStart=0,metricEnd=0;
    int windowFrames;quint64 expectedPublication;
    {QMutexLocker lock(&bar->m_state->lock);
     windowFrames=bar->m_state->metricWindowFrames;expectedPublication=bar->m_state->metricsEpoch;}
    QObject::connect(hub,&SessionHub::replayPosition,&progress,[&](qint64 fileFrame,qint64){
        delivered=fileFrame;
        if(delivered-windowStart>=windowFrames){
            metricStart=windowStart;metricEnd=delivered;windowStart=delivered;++expectedPublication;
        }
    });
    hub->replayTogglePlay();
    waitUntil([&]{return hub->currentFrameIndex()>10000 && map->m_tdmStates[71].valid;},"replay with valid TDM stats");
    hub->replayPause();
    waitUntil([&]{QMutexLocker g(&rt->m_streamState->lock);return hub->currentFrameIndex()==origin+delivered && rt->m_streamState->totalSamples.value(17)==hub->currentFrameIndex()
        && rt->m_streamState->buffers.value(17).size()==4800 && bar->m_seen==expectedPublication;},"drain page to paused frame");
    rt->refresh();
    const auto next=hub->currentFrameIndex();
    auto *left=rt->m_stackLeftView,*right=rt->m_stackRightView;
    auto checkTraces=[&](int n){
        const int rows=n>16?(n+1)/2:n;
        require(left->m_traces.size()==rows && right->m_traces.size()==n-rows,"balanced partition");
        require(right->isVisible()==(n>16),"no unused column");
        if(n>16)require(right->m_layoutRows==left->m_layoutRows && right->bandPlot(0).height()==left->bandPlot(0).height(),"same height and voltage scale");
        require(hub->currentFrameIndex()==next && left->m_sampleRate==fs/4 &&
                std::abs(left->m_timeSpanSeconds-.2398)<1e-10 && rt->m_rtTimeHint->text().contains("239.8"),"paused frame, per-slot rate and actual span");
        for(int i=0;i<n;++i){
            const auto &t=i<rows?left->m_traces[i]:right->m_traces[i-rows];
            require(t.channel==ids[i] && t.data.size()==1200,"ordered typed trace, complete window");
            qint64 f=next-4800;f+=(t.channel.slot-int(f%4)+4)%4;
            for(double sample:t.data){
                require(f>=origin && f<origin+nframes,"fixture address");
                const uint word=qFromLittleEndian<quint32>(frames.constData()+(f-origin)*kFrameBytes+4*t.channel.adc);
                require(sample==(word&kAdcSampleMask)*1.8/4096,"unmodified ADC sample and exact relative slot");
                f+=4;
            }
        }
    };
    const auto savedMap=map->m_tdmStates;
    require(metricEnd>metricStart,"complete reference metric window");
    for(int lane=0;lane<1024;++lane){
        double sum=0,sumSq=0;int count=0;
        for(qint64 f=metricStart+(lane%4-(metricStart+origin)%4+4)%4;f<metricEnd;f+=4){
            const uint word=qFromLittleEndian<quint32>(frames.constData()+f*kFrameBytes+4*(lane/4));
            const double v=(word&kAdcSampleMask)*1.8/4096;
            sum+=v;sumSq+=v*v;++count;
        }
        const double rms=std::sqrt(qMax(0.,sumSq/count-(sum/count)*(sum/count)));
        require(savedMap[lane].valid && std::abs(savedMap[lane].rms-rms)<1e-9,"RMS matches last complete source window");
    }
    auto mapFills=[&](){
        auto pm=map->grab();const auto im=pm.toImage();const QRectF grid=map->mapRect();
        QVector<QRgb> pixels;
        for(int adc=0;adc<256;++adc)for(int slot=0;slot<4;++slot){
            const auto pt=QPointF(grid.x()+(adc%16+.25+.5*(slot%2))*grid.width()/16,
                                  grid.y()+(adc/16+.25+.5*(slot/2))*grid.height()/16)*pm.devicePixelRatio();
            pixels<<im.pixel(int(pt.x()),int(pt.y()));
        }
        return pixels;
    };
    const auto fills=mapFills();
    for(int lane=0;lane<1024;++lane){
        const double value=savedMap[lane].rms;
        const QColor expected=map->activityColor(std::log1p(8*value/map->metricMax())/std::log(9.));
        const QColor got=QColor::fromRgb(fills[lane]);
        require(qAbs(got.red()-expected.red())<=2 && qAbs(got.green()-expected.green())<=2 &&
                qAbs(got.blue()-expected.blue())<=2,"all band center colors encode RMS, including pinned lanes");
    }
    for(int n:{32,31,17,16,4,1}){
        group->setChannels(ids.mid(0,n));rt->refresh();QApplication::processEvents();
        checkTraces(n);
        std::printf("monitor: %d lanes %lld+%lld, plotting width %.0f px, 1200 exact samples/lane\n",
            n,(long long)left->m_traces.size(),(long long)right->m_traces.size(),left->bandPlot(0).width());
        if(n==32){
            group->focus({17,1},true);
            require(rt->m_laneCount->text().contains(QStringLiteral("焦点未绘制")) && group->channels().size()==32,"full group cannot be displaced by transient focus");
            checkTraces(32);group->focus(ids.first(),true);
        }
        if(n==17 || n==4 || n==1)saveView(&w,"monitor-dark-"+QString::number(n));
        if(n!=4)continue;
        require(left->bandPlot(0).width()>=960 && map->mapRect().width()>=240 && map->mapRect().width()==map->mapRect().height(),"study plot width and preserved map");
        clickItem(bar->m_pins,1);require(group->focusedChannel()==ids[1] && left->m_traces[1].focused,"pin list focuses without editing");
        checkTraces(4);require(group->channels()==ids.mid(0,4),"no implicit pin change");
        clickItem(bar->m_pins,0);
        rt->m_settingsButton->click();QApplication::processEvents();
        require(pane->isVisible() && rt->m_rtPointsSpin->isVisible() && rt->m_lossLabel->isVisible(),"settings available without hiding status");
        checkTraces(4);saveView(&w,"monitor-settings");
        rt->saveRealtimeConfig();require(rt->m_cfgMgr->load()["Realtime"]["display_settings_open"]=="1","remember settings drawer");
        rt->m_stackYScaleCombo->setCurrentIndex(1);
        require(left->m_yScaleMode==StackWaveformView::AdaptiveYScale && rt->m_rtTimeHint->text().contains(QStringLiteral("各路自适应")),"adaptive scale explicitly identified");
        checkTraces(4);rt->m_stackYScaleCombo->setCurrentIndex(0);
        rt->m_viewModeCombo->setCurrentIndex(0);
        require(rt->m_waveWidgets.first()->m_series.first().data==left->m_traces.first().data &&
                rt->m_waveWidgets.first()->m_series.first().color==channelSignalColor(ids[0],rt->m_plotBackground),"grid and stack share samples and identity");
        rt->m_viewModeCombo->setCurrentIndex(1);
        rt->m_settingsButton->click();checkTraces(4);
        auto *spike=w.m_pageSpike;
        spike->m_phaseOffset->setCurrentIndex(1);spike->m_observation->setAttribute(Qt::WA_DontShowOnScreen);
        bar->openObservation();auto *ob=spike->m_observation;
        require(ob->isVisible() && ob->group()[0]==68 && ob->m_wave->channelLabel(68)==channelDisplayName(ids[0]),"detector ID 68 labels source ADC17/R3");
        bool correctTitle=false;for(auto *label:ob->findChildren<QLabel*>("observationChannelTitle"))
            if(label->text()==channelDisplayName(ids[0]))correctTitle=true;
        require(correctTitle && ob->m_wave->m_colors[0]==channelSignalColor(ids[0],rt->m_plotBackground) &&
                ob->m_summary->text().contains(QStringLiteral("µV")),"observation label, slot color and input-referred units");
        ob->close();
        w.m_themeManager->apply("light");w.resize(1280,720);QApplication::processEvents();
        require(w.size()==QSize(1280,720) && map->mapRect().width()>=240 && map->mapRect().width()==map->mapRect().height(),"small native layout");
        require(rt->m_plotBackground.lightness()>145 && channelSignalColor(ids[0],rt->m_plotBackground).lightness()<145,"light theme contrast");
        checkTraces(4);saveView(&w,"monitor-light-4");
        w.m_themeManager->apply("dark");w.resize(1440,900);QApplication::processEvents();
        require(mapFills()==fills,"1024 TDM tile centers unchanged by list, theme and layout");
        for(int lane=0;lane<1024;++lane)require(savedMap[lane].rms==map->m_tdmStates[lane].rms,"layout does not change measured RMS");
    }
    group->setChannels(ids);QApplication::processEvents();rt->refresh();
    require(rt->m_rtStatus->isVisible() && rt->m_rtStatus->text().contains(QStringLiteral("上限 32")) && left->m_traces.isEmpty(),"folded settings do not swallow errors");
    group->setChannels(ids.mid(0,4));group->focus(ids[0],true);
    rt->m_tdmCheckbox->click();
    require(!hub->tdmContext()->enabled() && left->m_sampleRate==fs,"page's own direct toggle updates timebase");
    rt->m_tdmCheckbox->click();
    require(hub->tdmContext()->enabled() && left->m_sampleRate==fs/4,"page's own TDM toggle updates timebase");
    // Only the test fixture confirms this known mapping; the production guard remains active.
    auto *ob=w.m_pageSpike->m_observation;
    hub->replayJumpStart();bar->openObservation();
    require(!w.m_pageSpike->m_phaseConfirmed->isChecked(),"seek revokes TDM confirmation");
    w.m_pageSpike->m_yScaleSpin->setValue(5000);w.m_pageSpike->m_phaseConfirmed->setChecked(true);
    ob->resize(1120,720);hub->replayTogglePlay();
    waitUntil([&]{return ob->m_wave->m_hasData && ob->m_wave->m_totalSamples>1800;},"continuous TDM observation with known offset");
    hub->replayPause();saveView(ob,"observation-tdm");ob->close();
    SystemStatus fault;fault.controlLink=ControlLinkState::Error;w.m_statusBar->updateFromStatus(fault);
    require(w.m_statusBar->m_fileSource->isVisible() && w.m_statusBar->m_connBadge->isVisible(),"read-only badge does not mask control fault");
    std::printf("PASS: 1024 RMS vs source frames [%lld,%lld); 1024 tile colors; paused pin focus, drawer, both view modes, themes, offset labels, extrema/gaps and source guards\n",
                (long long)(origin+metricStart),(long long)(origin+metricEnd));
    w.m_sessionToolbar->replayStopRequested();
    require(!w.m_statusBar->m_fileSource->isVisible(),"file badge removed when source closed");
}
