#include <QtCore>
#include <QtWidgets>
#include <QtNetwork>
#include <iostream>
#include "core/observation_group.h"
#include "core/channel_address_state.h"
#include "core/tdm_context.h"
#include "core/network_state.h"
#include "config/config_manager.h"
#include "service/session_hub.h"
#include "ui/raw_overlay_panel.h"
#include "ui/widgets/recording_panel.h"

#define private public
#include "ui/realtime_plot_panel.h"
#include "ui/analyzer_panel.h"
#undef private

using namespace ccv2;
extern bool allPassed;
bool spinUntil(const std::function<bool()> &ready,int timeout);

void observationWorkflow(){
    auto check=[](bool ok,const char *msg){if(!ok){std::cerr<<"FAIL: "<<msg<<'\n';allPassed=false;}return ok;};
    QTemporaryDir dir;
    ConfigManager cfg(dir.filePath("observation.ini"));
    NetworkState net("127.0.0.1",1,1);
    ChannelAddressState hardware;
    hardware.setSelectedPairs({{4,1}});
    ObservationGroup observation;
    SessionHub hub;
    hub.setPhaseEvidenceRoot(dir.filePath("phase"));
    hub.tdmContext()->setState(true,true);
    RecordingPanel recording;
    recording.setTriggerTdmSlot(0);
    RawOverlayPanel overlay(&hub,&hardware);
    RealtimePlotPanel realtime(&cfg,&net,&hardware);
    AnalyzerPanel analyzer(&cfg,&net,&hardware);
    realtime.setSessionHub(&hub);analyzer.setSessionHub(&hub);
    overlay.setObservationGroup(&observation);realtime.setObservationGroup(&observation);analyzer.setObservationGroup(&observation);
    int focusId=-1;
    QObject::connect(&observation,&ObservationGroup::focused,&overlay,[&](int id,bool tdm){if(tdm)focusId=id;});
    const auto origRt=realtime.m_rtChEdit->text(),origAnalysis=analyzer.m_channelsEdit->text();
    observation.add({{17,3},{21,0},{17,3},{-1,1}});
    check(observation.channels().size()==2 && observation.adcs(true)==QVector<int>({17,21}),"dedupe and ADCs");
    check(observation.slotsFor(17,true)==QVector<int>{3},"explicit slot survives opposite slot pair");
    check(observation.slotsFor(21,false)==QVector<int>{0},"another explicit slot survives opposite pair");
    auto *choose=overlay.findChild<QPushButton*>("rawOverlaySelect");
    check(choose && choose->text().contains("2/1024"),"overlay follows two exact slots");
    check(realtime.observationSlots(17,true)==QVector<int>{3} && realtime.parseChannels()==QVector<int>({17,21}),"realtime follows exact slots");
    check(analyzer.getChannels().second==QVector<int>({17,21}) && analyzer.observationSlots(17,true)==QVector<int>{3},"analyzer follows exact slots");
    observation.focus({17,3},true);
    check(focusId==71,"canonical relative focus ID");
    check(recording.triggerTdmSlot()==0 && hardware.selectedGlobalChannels()==QVector<int>{17},"trigger and hardware selections independent");
    realtime.m_observationSource->setCurrentIndex(1);analyzer.m_observationSource->setCurrentIndex(1);
    auto *overlaySource=overlay.findChild<QComboBox*>("observationSource");overlaySource->setCurrentIndex(1);
    observation.setChannels({{19,1}});
    check(choose->text().contains("1024/1024"),"overlay local selection restored and independent");
    check(realtime.m_rtChEdit->text()==origRt && !realtime.usingSharedGroup(),"realtime local input preserved");
    check(analyzer.m_channelsEdit->text()==origAnalysis && !analyzer.usingSharedGroup(),"analyzer local input preserved");
    analyzer.m_observationSource->setCurrentIndex(0);observation.add({{20,1},{21,3}});
    bool rejected=false;try{analyzer.getChannels();}catch(const std::exception &){rejected=true;}
    check(rejected,"analysis refuses oversized group without changing local list");

    QTcpServer ctrl,source;
    if(!check(ctrl.listen(QHostAddress::LocalHost) && source.listen(QHostAddress::LocalHost),"trigger fixture listen"))return;
    QObject::connect(&ctrl,&QTcpServer::newConnection,&ctrl,[&](){
        auto *s=ctrl.nextPendingConnection();QObject::connect(s,&QTcpSocket::readyRead,s,[s](){s->readAll();});
    });
    SessionHub::TriggerConfig trigger;
    trigger.enabled=true;trigger.channel=17;trigger.tdmSlot=recording.triggerTdmSlot();trigger.thresholdV=.9;
    hub.setTriggerConfig(trigger);
    int fired=0;QObject::connect(&hub,&SessionHub::triggerFired,&hub,[&](){++fired;});
    if(!check(hub.start("127.0.0.1",ctrl.serverPort(),source.serverPort(),"ctre",20000) &&
        spinUntil([&](){return hub.isConnected() && source.hasPendingConnections();},3000),"trigger fixture connected"))return;
    auto *socket=source.nextPendingConnection();
    auto send=[&](int start,int highSlot){
        QByteArray data(64*kFrameBytes,Qt::Uninitialized);
        for(int i=0;i<64;++i){
            const quint32 f=start+i;const bool high=int(f%4)==highSlot;
            for(int c=0;c<kChannelsTotal;++c)
                qToLittleEndian<quint32>((f<<12)|(c==17 && high?3500:1000),data.data()+i*kFrameBytes+4*c);
        }
        return socket->write(data)==data.size() && spinUntil([&](){return hub.currentFrameIndex()>=start+64;},2000);
    };
    check(send(0,-1),"prime trigger on low signal");
    observation.focus({17,3},true);
    hub.tdmContext()->setPair02(false);
    check(recording.triggerTdmSlot()==0,"recording editor keeps slot 0 after pair changes");
    check(send(64,1) && fired==0,"slot 1 threshold crossing ignored after pair change");
    check(send(128,0) && spinUntil([&](){return fired>0;},1000) && fired==1,"slot 0 still triggers");
    hub.stop();
    std::cout<<"Observation workflow: shared/local ADC+slot, hardware isolation, localhost trigger independence\n";
}
