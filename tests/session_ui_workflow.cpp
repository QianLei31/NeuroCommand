#include <QtWidgets>
#include <QtNetwork>
#include <QtEndian>
#include <cstdio>
#include <stdexcept>
#include <cmath>
#include "core/constants.h"
#include "core/wire_format.h"
#include "core/tdm_context.h"
#include "core/observation_group.h"
#include "config/config_manager.h"
#include "io/session_recorder.h"
#include "io/session_manifest.h"
#include "io/matlab_channel_exporter.h"
#include "service/session_hub.h"
#include "service/spike_detect_worker.h"
#include "signal/spike_snippet_store.h"
#define private public
#include "ui/command_center_main_window.h"
#include "ui/chip_diagnostics_panel.h"
#include "ui/widgets/session_toolbar.h"
#include "ui/widgets/recording_panel.h"
#include "ui/spi_control_panel.h"
#include "ui/spike_panel.h"
#include "ui/widgets/activity_map_view.h"
#include "ui/widgets/observation_window.h"
#include "ui/widgets/channel_bar.h"
#include "ui/sweep_plot_panel.h"
#undef private

using namespace ccv2;
void monitorLayoutWorkflow(CommandCenterMainWindow &w,const QString &out,QByteArray frames);
void analyzerWorkspaceWorkflow(CommandCenterMainWindow &w,const QString &out);
void arraySpectrumWorkflow(CommandCenterMainWindow &w,const QString &out);
int tdmHardwareWorkflow();
static void must(bool ok,const char *why){if(!ok)throw std::runtime_error(why);}
template<class F> static bool spin(F ready,int limit=5000){
    QElapsedTimer t;t.start();do{QApplication::processEvents(QEventLoop::AllEvents,10);if(ready())return true;QThread::msleep(2);}while(t.elapsed()<limit);return false;
}
static QByteArray block(int first,int n,int peak=-1,bool repeat=false){
    QByteArray b(n*kFrameBytes,Qt::Uninitialized);
    for(int i=0;i<n;++i)for(int c=0;c<256;++c){
        int f=first+i,adc=1000;
        if(c==17 && f==peak)adc=3500;
        if(c==17 && repeat && f%100>=30 && f%100<=34)adc=150;
        qToLittleEndian<quint32>((quint32(f)<<12)|adc,b.data()+i*kFrameBytes+4*c);
    }
    return b;
}
static void writeNew(const QString &path,const QByteArray &b){QFile f(path);must(f.open(QIODevice::WriteOnly|QIODevice::NewOnly)&&f.write(b)==b.size(),"fixture write");}
static QString session(const QString &out,const QString &name,bool tdm,bool complete,double fs){
    SessionRecorder sr;SessionMetadata meta;meta.sampleRate=fs;meta.tdmKnown=true;meta.tdmEnabled=tdm;meta.tdmEvenFirst=false;
    auto path=sr.start(out,name,0,meta);must(!path.isEmpty(),"fixture session");
    must(sr.write(block(0,8192,-1,true)) && sr.stop(complete,complete?"user_stop":"stream_incomplete",complete?0:2,0),"fixture close");return path;
}
static QPushButton *button(QWidget *p,const QString &s){for(auto *b:p->findChildren<QPushButton*>())if(b->text()==s)return b;throw std::runtime_error("missing button");}
static bool visibleNotice(QWidget &w,const QString &s){for(auto *b:w.findChildren<QLabel*>())if(b->isVisible() && (b->text().contains(s)||b->toolTip().contains(s)))return true;
    for(auto *b:w.findChildren<QPlainTextEdit*>())if(b->isVisible()&&b->toPlainText().contains(s))return true;return false;}
static QPointF cellPoint(ActivityMapView &map,int adc,double y,double x=.5){
    const auto grid=map.mapRect();
    return {grid.x()+(adc%16+x)*grid.width()/16,grid.y()+(adc/16+y)*grid.height()/16};
}
static void clickMap(ActivityMapView &map,int adc,double y,double x=.5){
    const auto pos=cellPoint(map,adc,y,x);
    QMouseEvent e(QEvent::MouseButtonPress,pos,map.mapToGlobal(pos.toPoint()),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(&map,&e);
}
static int amplitude(int adc,int slot){
    const int gain=adc==17?16:1+(adc*7+adc/16)%16;
    return (32<<slot)*(slot==0?1:2)*gain/16;
}
static QByteArray phaseBlock(int origin,int count,int halfCycles=1){
    QByteArray b(count*kFrameBytes,Qt::Uninitialized);
    for(int n=0;n<count;++n){
        const int frame=origin+n,slot=frame%4;
        for(int adc=0;adc<256;++adc){
            const int v=1800+100*slot+((frame/4/halfCycles)%2?1:-1)*amplitude(adc,slot);
            qToLittleEndian<quint32>((quint32(frame)<<12)|v,b.data()+n*kFrameBytes+adc*4);
        }
    }
    return b;
}
static void tdmMapWorkflow(CommandCenterMainWindow &w,QTcpSocket *&stream,const QString &out,const int &mockSpi){
    auto *hub=w.m_sessionHub;auto *tb=w.m_sessionToolbar;
    auto *map=w.findChild<ActivityMapView*>();auto *pins=w.findChild<ObservationGroup*>();
    hub->tdmContext()->setModeRequestHandler([hub](bool enabled){hub->tdmContext()->setEnabled(enabled);});
    auto *direct=w.findChild<QPushButton*>("channelModeDirect");
    auto *tdm=w.findChild<QPushButton*>("channelModeTdm");
    const auto screenshotDir=qEnvironmentVariable("NL_CHANNEL_MAP_SCREENSHOT_DIR");
    auto save=[&](QWidget &widget,const QString &name){
        if(screenshotDir.isEmpty())return;
        QApplication::sendPostedEvents(nullptr,QEvent::LayoutRequest);
        QApplication::processEvents();
        must(widget.grab().save(QDir(screenshotDir).filePath(name+".png")),"save native channel map");
    };
    auto *mapTab=button(&w,QStringLiteral("通道总览"));
    auto *hardwareTab=button(&w,QStringLiteral("硬件控制"));
    auto *sidebar=w.findChild<QFrame*>("persistentSpiPane");
    must(map && pins && sidebar && direct && tdm && sidebar->isAncestorOf(map) && w.findChildren<ActivityMapView*>().size()==1,"one map inside existing sidebar");
    w.m_pageDiagnostics->setBusy(true);
    auto *readonlyTab=button(&w,QStringLiteral("实时波形"));
    must(readonlyTab->isEnabled() && !w.m_pageSpi->isEnabled() && !w.m_sessionToolbar->isEnabled(),
         "diagnostic permits browsing without unlocking hardware");
    readonlyTab->click();
    w.m_pageDiagnostics->setBusy(false);
    button(&w,QStringLiteral("通道图"))->click();
    auto *routingScroll=w.findChild<QScrollArea*>("routingMapScroll");
    must(routingScroll,"scrollable routing map, independent of ADC overview");
    for (auto size : {QSize(1280,720),QSize(1366,768)}) {
        w.resize(size);QApplication::processEvents();
        auto *mapView=routingScroll->findChild<QGraphicsView*>();
        must(w.size()==size && routingScroll->isVisible() && mapView &&
             mapView->minimumWidth()==420 && routingScroll->viewport()->width()>=420,
             "routing page fits compact screens without shrinking the sidebar overview");
        save(w,QString("routing-%1x%2").arg(size.width()).arg(size.height()));
    }
    button(&w,QStringLiteral("实时波形"))->click();
    for(auto size:{QSize(1280,720),QSize(1440,900)}){
        w.resize(size);hardwareTab->click();QApplication::processEvents();
        const auto old=w.m_stack->geometry();const int oldWidth=sidebar->width();
        mapTab->click();QApplication::processEvents();
        must(map->isVisible() && map->mapRect().width()>=240 && map->mapRect().width()==map->mapRect().height(),"larger square without taking plot width");
        must(old==w.m_stack->geometry() && oldWidth==sidebar->width(),"map costs no plot or sidebar space");
    }
    must(direct->isChecked() && tdm->isEnabled(),"mode buttons discoverable before incoming data");
    const auto emptyGrid=map->grab();
    const auto emptyImage=emptyGrid.toImage();
    for(int adc=0;adc<256;++adc){
        must(map->laneAt(cellPoint(*map,adc,.5))==ObservationChannel{adc,-1},"every direct ADC is a unique cell");
        const auto pixel=cellPoint(*map,adc,.12,.19)*emptyGrid.devicePixelRatio();
        must(emptyImage.pixelColor(int(pixel.x()),int(pixel.y())).rgb()==map->emptyTileColor().rgb(),"no-data cell has a neutral fill, not RMS");
    }
    must(map->valueText({255,-1})==QStringLiteral("等待数据"),"no fictitious voltage in an empty cell");
    clickMap(*map,255,.5);must(pins->focusedChannel()==ObservationChannel{255,-1},"last direct tile is ADC 255");
    save(*sidebar,"direct-256-idle");save(w,"workspace-direct-256");

    hub->setReferenceMode(SessionHub::RefOff);
    tb->runToggleRequested();
    must(spin([&]{return stream && hub->isConnected();}),"mock live receive");
    auto send=[&](const QByteArray &data){
        QElapsedTimer clock;clock.start();
        for(qsizetype offset=0;offset<data.size();){
            const auto count=qMin<qsizetype>(256*kFrameBytes,data.size()-offset);
            must(stream->write(data.constData()+offset,count)==count,"loopback write");
            stream->flush();offset+=count;
            spin([&]{return clock.elapsed()>=1000.0*offset/(kFrameBytes*hub->sampleRate());});
        }
    };
    send(block(0,4096));
    must(spin([&]{return map->m_states[17].valid && hub->currentFrameIndex()==4096;}),"direct ADC window");
    must(!map->m_tdmDisplay && map->m_states[17].rms<1e-6,"direct view before TDM switch");
    must(hub->startRecording(out,"mode_lock"),"live recorder fixture");
    must(!tdm->isEnabled() && !direct->isEnabled(),"interpretation locked while recording");
    tdm->click();must(!hub->tdmContext()->enabled(),"recording interpretation cannot change from the map");
    hub->stopRecording();
    tdm->click();
    must(tdm->isChecked() && map->m_tdmDisplay &&
         hub->tdmContext()->enabled() && w.m_pageSweep->m_tdmCheck->isChecked(),"TDM switch is on the map and synchronized");
    send(phaseBlock(4096,8192));
    const double lsb=1.8/4096;
    must(map->activityColor(.5-1e-9).rgb()==map->activityColor(.5+1e-9).rgb(),"color ramp continuous at midpoint");
    auto valid=[&](){
        for(int adc=0;adc<256;++adc) for(int s=0;s<4;++s){
            const auto &v=map->m_tdmStates[adc*4+s];
            const double a=amplitude(adc,s)*lsb;
            if(!v.valid || !std::isfinite(v.rms) || !std::isfinite(v.p2p) || v.packetLoss || v.saturated || std::abs(v.rms/a-1)>0.0001 ||
               std::abs(v.p2p-2*a)>1e-8) return false;
        }
        return true;
    };
    auto checkMap=[&](){
        must(map->m_tdmDisplay,"same map presents four TDM slots");
        const auto pix=map->grab();const auto img=pix.toImage();
        for(int adc=0;adc<256;++adc)for(int slot=0;slot<4;++slot){
            const double x=(slot%2+.5)/2,y=(slot/2+.5)/2;
            must(map->laneAt(cellPoint(*map,adc,y,x))==ObservationChannel{adc,slot},"map routes each distinct tile to the correct ADC and slot");
            const auto sample=cellPoint(*map,adc,y,x)*pix.devicePixelRatio();
            const auto got=img.pixelColor(int(sample.x()),int(sample.y()));
            const auto expected=map->activityColor(std::log1p(8.*amplitude(adc,slot)/amplitude(17,3))/std::log(9.));
            const bool match=std::abs(got.red()-expected.red())<=2 && std::abs(got.green()-expected.green())<=2 &&
                              std::abs(got.blue()-expected.blue())<=2;
            if(!match)std::fprintf(stderr,"ADC %d / R%d: RGB %s expected %s\n",adc,slot,got.name().toLatin1().constData(),expected.name().toLatin1().constData());
            must(match,"rendered tile carries its slot's own RMS");
        }
        for(int slot=0;slot<4;++slot){
            clickMap(*map,17,(slot/2+.5)/2,(slot%2+.5)/2);
            must(pins->focusedChannel()==ObservationChannel{17,slot},"mouse click selects exact slot");
        }
    };
    must(spin(valid),"all 1024 live RMS and P2P values");
    checkMap();
    must(w.findChild<QLabel*>("channelModeHeading")->text().contains(QStringLiteral("256 ADC × 4")),"visible hierarchy: four slots per ADC");
    save(*sidebar,"tdm-1024-all");save(w,"workspace-tdm-1024");
    auto *pin=w.findChild<QPushButton*>("pinFocusedChannel");
    pin->click();
    hub->tdmContext()->setPair02(false);
    checkMap();
    must(pins->channels()==QVector<ObservationChannel>{{17,3}},"waveform pair leaves the full map and exact pin alone");
    hardwareTab->click();must(!w.m_channelBar->m_refresh.isActive(),"hidden sidebar does not repaint");
    mapTab->click();must(w.m_channelBar->m_refresh.isActive(),"reopen restarts updates");
    must(mockSpi==0,"geometry test changes only the simulated source interpretation");
    tb->runToggleRequested();
    must(spin([&]{return hub->state()==SessionHub::State::Idle;}),"live stop drained before replacing source");
    hub->tdmContext()->setState(false,true);pins->setChannels({});
    SessionRecorder writer;SessionMetadata m;m.sampleRate=20000;m.frameOrigin=5;m.tdmKnown=true;m.tdmEnabled=true;m.tdmEvenFirst=false;
    const QString path=writer.start(out,"tdm_origin5",0,m);
    must(!path.isEmpty() && writer.write(phaseBlock(5,8192)) && writer.stop(true,"user_stop",0,0),"TDM session with offset origin");
    tb->replayLoadRequested(path);must(hub->isReplaying() && tdm->isChecked() && !hub->tdmContext()->pair02(),"manifest restores TDM");
    must(!map->m_tdmStates[17*4].valid,"source switch clears old colors");
    tb->replayTogglePlayRequested();must(spin(valid),"all 1024 replay values with source frame origin 5");
    hub->replayPause();checkMap();
    direct->click();clickMap(*map,255,.75);
    must(pins->focusedChannel()==ObservationChannel{255,-1} && !map->m_tdmDisplay,"return to direct ADC picking");
    tb->replayStopRequested();
    std::printf("PASS: 256 direct cells, 1024 rendered and routed TDM tiles; live and replay origin 5; single composite grid independent of waveform pair; ADC17 RMS %.4f/%.4f/%.4f/%.4f mV\n",
        amplitude(17,0)*lsb*1000,amplitude(17,1)*lsb*1000,amplitude(17,2)*lsb*1000,amplitude(17,3)*lsb*1000);
}

int main(int argc,char **argv){
    QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    Q_INIT_RESOURCE(theme);
    QStandardPaths::setTestModeEnabled(true);
    if(app.arguments().contains("--tdm-hardware"))return tdmHardwareWorkflow();
    app.setOrganizationName("NLOfflineAudit");
    app.setApplicationName("WorkflowTest_"+QString::number(QCoreApplication::applicationPid()));
    QTemporaryDir tmp; if(!tmp.isValid())return 2;
    QTcpServer ctrl,data;must(ctrl.listen(QHostAddress::LocalHost,0)&&data.listen(QHostAddress::LocalHost,0),"loopback listen");
    QTcpSocket *stream=nullptr;int mockSpi=0;
    QObject::connect(&data,&QTcpServer::newConnection,&data,[&]{stream=data.nextPendingConnection();});
    QObject::connect(&ctrl,&QTcpServer::newConnection,&ctrl,[&]{
        auto *s=ctrl.nextPendingConnection();QObject::connect(s,&QTcpSocket::readyRead,s,[&,s]{
            const QByteArray b=s->readAll();if(b.startsWith("spi")){++mockSpi;s->write(QByteArray(12,0));s->flush();}
        });
    });
    ConfigManager config;auto cfg=config.load();cfg["Network"]["host"]="127.0.0.1";cfg["Network"]["port"]=QString::number(ctrl.serverPort());
    cfg["Network"]["data_port"]=QString::number(data.serverPort());cfg["Network"]["word_bytes"]="4";cfg["Network"]["wire_profile"]="u32_count20";
    cfg["Recording"]["save_dir"]=tmp.path();cfg["Recording"]["warn_free_space_gb"]="0";cfg["Session"]["tdm_enabled"]="0";cfg["Session"]["tdm_phase"]="0";
    if(app.arguments().contains("--analyzer-workspace")){
        cfg["UI"]["control_sidebar_visible"]="1";cfg["UI"]["theme"]="dark";
        cfg["Analyzer"]["channels"]="17,21";cfg["Analyzer"]["stats_source"]="";
        cfg["Analyzer"]["channel_source"]="0";cfg["Signal"]["sampling_rate"]="20480";
        cfg["Signal"]["wave_points"]="256";cfg["Signal"]["refresh_hz"]="10";
        cfg["Signal"]["fft_points"]="2048";cfg["Signal"]["fft_window"]="hann";cfg["Signal"]["fft_bandwidth_hz"]="10240";
        cfg["Signal"]["fft_enabled"]="1";cfg["Signal"]["fft_y_mode"]="psd_db";
    }
    if(app.arguments().contains("--monitor-layout")){
        cfg["UI"]["control_sidebar_visible"]="1";cfg["UI"]["theme"]="dark";
        cfg["Realtime"]["wave_points"]="1200";cfg["Realtime"]["view_mode"]="stack";
        cfg["Realtime"]["stack_y_mode"]="fixed";cfg["Realtime"]["signal_mode"]="dc";cfg["Realtime"]["reference_mode"]="0";
        cfg["Realtime"]["display_settings_open"]="0";
    }
    cfg["SpikePanel"]["input_gain"]="60";cfg["SpikePanel"]["threshold_units"]="input_referred";cfg["SpikePanel"]["threshold_mode"]="1";
    cfg["SpikePanel"]["threshold_value"]="50";cfg["SpikePanel"]["polarity"]="1";cfg["SpikePanel"]["notch_hz"]="0";must(config.save(cfg),"isolated config save");

    CommandCenterMainWindow w;w.setAttribute(Qt::WA_DontShowOnScreen);w.resize(1440,900);w.show();QApplication::processEvents();
    auto *hub=w.m_sessionHub;auto *tb=w.m_sessionToolbar;auto *rec=w.m_recordingPanel;
    try{
        {
            SessionToolbar controls;int recClicks=0,runClicks=0;
            QObject::connect(&controls,&SessionToolbar::recordToggleRequested,[&]{++recClicks;});
            QObject::connect(&controls,&SessionToolbar::runToggleRequested,[&]{++runClicks;});
            for(auto *b:{controls.m_runBtn,controls.m_recordBtn}){
                b->click();
                QKeyEvent down(QEvent::KeyPress,Qt::Key_Space,Qt::NoModifier),up(QEvent::KeyRelease,Qt::Key_Space,Qt::NoModifier);
                QApplication::sendEvent(b,&down);QApplication::sendEvent(b,&up);
            }
            must(recClicks==1 && runClicks==1,"bare Space must not activate record or receive buttons");
        }
        if(app.arguments().contains("--analyzer-workspace")){analyzerWorkspaceWorkflow(w,tmp.path());w.close();return 0;}
        if(app.arguments().contains("--array-spectrum")){arraySpectrumWorkflow(w,tmp.path());w.close();return 0;}
        if(app.arguments().contains("--monitor-layout")){monitorLayoutWorkflow(w,tmp.path(),phaseBlock(5,32768,32));w.close();return 0;}
        if(app.arguments().contains("--tdm-map")) {tdmMapWorkflow(w,stream,tmp.path(),mockSpi); w.close();return 0;}
        auto *group=w.findChild<ObservationGroup*>();
        auto maps=w.findChildren<ActivityMapView*>();
        must(maps.size()==1 && group,"one global map");
        auto *map=maps.first();
        auto *mapTab=button(&w,QStringLiteral("通道总览"));
        auto *pin=w.findChild<QPushButton*>("pinFocusedChannel");
        must(pin && !map->isVisible(),"hardware sidebar initially visible");
        mapTab->click();QApplication::processEvents();
        auto clickCell=[&](int adc,double slotHalf){clickMap(*map,adc,slotHalf);};
        clickCell(17,.25);
        must(group->focusedChannel()==ObservationChannel{17,-1} && group->channels().isEmpty(),"focus does not pin");
        pin->click();must(group->channels()==QVector<ObservationChannel>{{17,-1}},"pin ADC17");
        button(&w,QStringLiteral("实时spike"))->click();w.m_pageSweep->observeChannelRequested(18,false);
        must(group->channels().size()==2 && !w.m_pageSpike->m_observation->isVisible(),"sweep pin does not pop window");
        button(&w,QStringLiteral("通道图"))->click();
        must(map->isVisible() && group->channels().size()==2,"cross-page pin and map");
        hub->tdmContext()->setState(true,true);clickMap(*map,17,.75,.25);
        must(group->focusedChannel()==ObservationChannel{17,2} && group->channels().size()==2,"exact relative slot focus");
        hub->tdmContext()->setState(false,true);
        w.m_pageSpike->m_observation->setAttribute(Qt::WA_DontShowOnScreen);
        w.m_channelBar->openObservation();
        must(w.m_pageSpike->m_observation->isVisible() && w.m_pageSpike->m_observation->sharedMode(),"explicit shared popout");
        group->setChannels({});
        must(w.m_pageSpike->m_observation->group().isEmpty(),"cleared pins never replaced by local defaults");
        w.m_pageSpike->m_observation->close();
        button(&w,QStringLiteral("硬件控制"))->click();
        button(&w,QStringLiteral("启动检查"))->click();
        // User-level trigger and ordinary receive actions, connected only to the disposable mock.
        rec->setSessionName("trigger_test");rec->setSplitBytes(0);
        rec->setTriggerSettings(true,17,900,true,0);rec->setTriggerTdmSlot(-1);rec->triggerSettingsChanged();
        tb->runToggleRequested();must(spin([&]{return stream && hub->isConnected();}),"mock source connect");
        int events=0;QObject::connect(hub,&SessionHub::triggerFired,&w,[&](quint64){++events;});
        auto inject=[&](const QByteArray &b){must(stream->write(b)==b.size(),"inject");stream->flush();};
        const auto pending=block(0,64,17)+block(64,192);
        inject(pending);
        while(stream->bytesToWrite()>0) must(stream->waitForBytesWritten(1000),"flush loopback");
        QElapsedTimer lag;lag.start();
        while(hub->currentFrameIndex()<256 && lag.elapsed()<2000) QThread::msleep(2);
        must(hub->currentFrameIndex()==256 && !hub->isRecording(),"several chunks precede GUI start");
        must(spin([&]{return hub->isRecording() && events>0;}),"arm and trigger");
        QTimer::singleShot(0,[]{
            if(auto *box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))box->button(QMessageBox::No)->click();
        });
        must(!w.close() && hub->isRecording() && hub->isConnected(),"cancel close preserves live recording");
        inject(block(256,64));must(spin([&]{return hub->recordedBytes()>=320*kFrameBytes;}),"tail recorded");
        // Force the low-space branch without filling any physical disk.
        w.m_recordWarnBytes=std::numeric_limits<qint64>::max();w.m_lastStorageCheckSec=-1;
        QMetaObject::invokeMethod(w.m_recTimer,"timeout",Qt::DirectConnection);
        must(!rec->triggerEnabled() && hub->recordingFinalizing(),"low disk disarms and starts drain");
        must(spin([&]{return !hub->isRecording();}) && hub->isConnected(),"record drains without stopping reception");
        const auto path=hub->recordingPath();SessionManifestData man;must(SessionManifest::read(path,&man),"read triggered manifest");
        QFile raw(QDir(path).filePath(man.parts[0].fileName));must(raw.open(QIODevice::ReadOnly),"read triggered BIN");auto b=raw.readAll();
        int hits=0;for(int i=0;i<b.size()/kFrameBytes;++i)if((qFromLittleEndian<quint32>(b.constData()+i*kFrameBytes+17*4)&4095)==3500)++hits;
        std::printf("trigger: event_frame=17 fired=%d first_saved_frame=%lld frames_saved=%lld retained_crossings=%d manifest_complete=%d\n",events,(long long)man.metadata.frameOrigin,(long long)man.totalFrames,hits,man.complete);
        must(events==1 && hits==1 && man.complete && man.metadata.triggerFrame==17 && man.metadata.frameOrigin==0 && b==pending+block(256,64),"trigger frame and exact BIN");
        inject(block(320,64,340));
        must(spin([&]{return hub->currentFrameIndex()>=384;}) && events==1 && !hub->isRecording(),
             "after a low-space stop, another crossing cannot create a file");
        auto diskCfg=w.m_cfgMgr.load();
        diskCfg["Recording"]["warn_free_space_gb"]="100000000";must(w.m_cfgMgr.save(diskCfg),"isolated low-space preflight");
        rec->setTriggerSettings(true,17,900,true,0);rec->triggerSettingsChanged();
        inject(block(384,64,400));
        must(spin([&]{return events>=2 && !rec->triggerEnabled();}) && !hub->isRecording() && hub->recordingPath()==path,
             "rearming without enough space cannot open another file");
        diskCfg=w.m_cfgMgr.load();diskCfg["Recording"]["warn_free_space_gb"]="0";w.m_cfgMgr.save(diskCfg);
        rec->setTriggerSettings(false,17,900,true,0);rec->triggerSettingsChanged();tb->runToggleRequested();
        must(spin([&]{return hub->state()==SessionHub::State::Idle;}),"receiver and distributor finished");
        tb->replayLoadRequested(path);
        must(hub->replayTriggerIndex()==17 && tb->m_triggerJump->isVisible(),"trigger seek available");
        tb->m_triggerJump->click();
        must(spin([&]{return hub->currentFrameIndex()==17;}),"jump to actual trigger sample");
        tb->replayStopRequested();
        // Inject actual waveforms into replay, never seed the spike counter directly.
        const auto good=session(tmp.path(),"direct",false,true,20000);
        tb->replayLoadRequested(good);must(hub->isReplaying(),"direct replay");
        button(&w,QStringLiteral("Spike留存"))->click();tb->replayTogglePlayRequested();
        must(spin([&]{return w.m_pageSpike->m_store.totalSpikes(17)>0;}),"inject/replay detected spikes");
        hub->replayPause();QApplication::processEvents();
        const auto before=w.m_pageSpike->m_store.totalSpikes(17);const auto epoch=hub->timelineEpoch();
        button(&w,QStringLiteral("通道图"))->click();button(&w,QStringLiteral("Spike留存"))->click();
        const auto after=w.m_pageSpike->m_store.totalSpikes(17);
        std::printf("retention: ADC17 before_tab=%lld after_return=%lld same_epoch=%d paused=%d\n",(long long)before,(long long)after,hub->timelineEpoch()==epoch,hub->state()==SessionHub::State::ReplayPaused);
        must(after>=before && before>0 && epoch==hub->timelineEpoch(),"spikes retained across tabs");
        tb->replayStopRequested();
        button(&w,QStringLiteral("启动检查"))->click();
        const double fractional=74404.7619047619;const auto other=session(tmp.path(),"tdm_incomplete",true,false,fractional);
        QStringList messages;QObject::connect(hub,&SessionHub::connectionEvent,&w,[&](const QString &t){messages<<t;});
        tb->replayLoadRequested(other);must(hub->isReplaying(),"incomplete replay");
        auto *spi=w.m_pageSpi;must(w.m_networkState->host()=="127.0.0.1" && w.m_networkState->port()==ctrl.serverPort(),"mock-only interlock");
        auto *send=button(spi,QStringLiteral("发送"));const bool canSend=send->isVisible()&&send->isEnabled();
        if(canSend){spi->m_spiDirectEdit->setText(QString(32,QLatin1Char('0')));send->click();spin([&]{return mockSpi>0&&!spi->isBusy();},1500);}
        spi->enqueueExternalCommands("replay lock",{QString(32,'0')});
        spin([&]{return mockSpi>0;},120);
        const auto warn=QStringLiteral("该 Session 数据可能不完整");
        std::printf("replay_mode: hw_send_visible_and_enabled=%d mock_received_writes=%d warning_emitted=%d warning_visible_on_default_page=%d\n",canSend,mockSpi,messages.join(" ").contains(warn),visibleNotice(w,warn));
        must(!canSend && !spi->isBusy() && mockSpi==0 && visibleNotice(w,warn),"replay read-only and global warning");
        button(&w,QStringLiteral("通道图"))->click();
        must(visibleNotice(w,warn),"warning persists across tabs");
        button(&w,QStringLiteral("启动检查"))->click();
        must(config.load()["Session"]["tdm_enabled"].toInt()==0,"replay never saves live settings");
        tb->replayStopRequested();
        must(!hub->tdmContext()->enabled() && hub->tdmContext()->pair02(),"live mode restored");
        std::printf("after_replay: initial_live_tdm=0 current_tdm=%d saved_ini_tdm=%d current_pair02=%d\n",hub->tdmContext()->enabled(),config.load()["Session"]["tdm_enabled"].toInt(),hub->tdmContext()->pair02());
        tb->replayLoadRequested(good);tb->replayTogglePlayRequested();must(spin([&]{return hub->currentFrameIndex()>300;}),"advance existing file");hub->replayPause();
        const auto oldPos=hub->currentFrameIndex();const auto bad=tmp.filePath("empty.bin");writeNew(bad,{});
        tb->replayLoadRequested(bad);
        std::printf("replace_with_empty: old_frame=%lld new_frame=%lld replay_still_loaded=%d error_state=%d displayed_time=%s\n",(long long)oldPos,(long long)hub->currentFrameIndex(),tb->m_replayLoaded,hub->state()==SessionHub::State::Error,tb->m_replayPosLabel->text().toUtf8().constData());
        must(hub->isReplaying() && tb->m_replayLoaded && hub->currentFrameIndex()==oldPos && visibleNotice(w,QStringLiteral("没有完整数据帧")),"invalid file preserves paused source and explains failure");
        // Actual export UI rounding and exporter's actual metadata output.
        rec->m_exportFsSpin->setValue(fractional);
        const auto rate=rec->m_exportFsSpin->value();auto exported=MatlabChannelExporter::exportAdcBin(QDir(other).filePath("ADC_DATA.bin"),tmp.filePath("export"),rate);
        must(exported.ok,"fixture export");QFile meta(tmp.filePath("export/metadata.txt"));must(meta.open(QIODevice::ReadOnly),"read export meta");
        const auto metadata=meta.readAll();const auto exact=QString::number(fractional,'g',17).toUtf8();
        must(std::abs(rate-fractional)<1e-8 && metadata.contains("source_rate_hz="+exact) && metadata.contains("export_rate_hz="+exact),"exact source clock");
        std::printf("export_clock: source=%.12f export_widget=%.12f contains_rounded_rate=%d drift_ms_per_hour=%.3f\n",fractional,rate,metadata.contains("74405"),3600000*(1-fractional/rate));
        MatlabChannelExportOptions opts;opts.overrideManifestRate=true;
        auto overrideResult=MatlabChannelExporter::exportAdcBin(other,tmp.filePath("override"),21000,opts);
        QFile overrideMeta(tmp.filePath("override/metadata.txt"));
        must(overrideResult.ok && overrideMeta.open(QIODevice::ReadOnly),"manual clock export");
        const auto both=overrideMeta.readAll();
        must(both.contains("source_rate_hz="+exact) && both.contains("export_rate_hz=21000") && both.contains("rate_overridden=1"),"manual override is traceable");
        // Exercise the actual session-wide recording status fanout.
        hub->recordingError(QStringLiteral("审阅用模拟录制错误"));QApplication::processEvents();
        std::printf("recording_error_display: main_toolbar_error_text_set=%d visible_on_default_page=%d\n",
            tb->m_recInfoLabel->text().contains(QStringLiteral("模拟录制错误")),visibleNotice(w,QStringLiteral("模拟录制错误")));
        must(visibleNotice(w,QStringLiteral("模拟录制错误")),"persistent global recording error");
        const auto shot=qEnvironmentVariable("NL_WORKFLOW_SCREENSHOT");
        if(!shot.isEmpty()){
            auto *ack=w.findChild<QPushButton*>("acknowledgeSessionWarning");
            for(int i=0;i<10 && ack && ack->isVisible();++i) ack->click();
            button(&w,QStringLiteral("实时波形"))->click();
            mapTab->click();map->lanePicked(17,-1);pin->click();
            hub->replayTogglePlay();spin([&]{return map->m_states[17].valid;},2000);
            must(map->m_states[17].valid,"global map receives real replay metrics");
            must(w.grab().save(shot),"save workspace screenshot");
            for(int adc:{23,40,112}){map->lanePicked(adc,-1);pin->click();}
            w.m_channelBar->openObservation();
            auto *win=w.m_pageSpike->m_observation;
            win->resize(1120,720);
            hub->replayPause();hub->replayJumpStart();hub->replayTogglePlay();
            spin([&]{return false;},310);
            must(win->grab().save(shot+".observation.png"),"save shared observation screenshot");
            win->close();
        }
        tb->replayStopRequested();
        spi->enqueueExternalCommands("loopback positive control",{QString(32,'0')});
        must(spi->isBusy(),"queued writes in progress");
        tb->replayLoadRequested(good);
        must(!hub->isReplaying(),"cannot open replay mid-batch");
        must(spin([&]{return mockSpi>=2 && !spi->isBusy();}),"real and dummy command received by mock");
        tb->replayLoadRequested(good);must(hub->isReplaying(),"opens after queue drained");
        w.close();
        auto *dlg=w.findChild<QProgressDialog*>("closeDrainProgress");
        must(dlg && dlg->isVisible() && dlg->labelText().contains(QStringLiteral("自动关窗")),"visible drain progress");
        button(dlg,QStringLiteral("取消自动关窗"))->click();
        must(spin([&]{return hub->state()==SessionHub::State::Idle;}) && w.isVisible(),"cancel only close intent, not safe drain");
        tb->replayLoadRequested(good);
        w.close();must(spin([&]{return !w.isVisible();}),"deferred close finishes after draining");return 0;
    }catch(const std::exception &e){std::fprintf(stderr,"FIXTURE ERROR: %s\n",e.what());w.close();return 1;}
}
