#include <QtWidgets>
#include <QtNetwork>
#include <QtEndian>
#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include "core/constants.h"
#include "core/tdm_context.h"
#include "service/session_hub.h"
#include "service/tdm_mode_worker.h"
#define private public
#include "ui/command_center_main_window.h"
#include "ui/chip_diagnostics_panel.h"
#include "ui/realtime_plot_panel.h"
#include "ui/analyzer_panel.h"
#include "ui/sweep_plot_panel.h"
#include "ui/spike_panel.h"
#include "ui/widgets/recording_panel.h"
#include "ui/widgets/session_toolbar.h"
#include "ui/widgets/activity_map_view.h"
#include "ui/spi_control_panel.h"
#undef private

using namespace ccv2;
namespace {
void require(bool ok,const char *why){
    if(!ok)throw std::runtime_error(why);
}

template<class F> void spin(F settled,const char *why){
    QElapsedTimer t;t.start();
    do{
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        if(settled())return;
        QThread::msleep(2);
    }while(t.elapsed()<8000);
    throw std::runtime_error(why);
}

struct SimulatedBoard {
    QTcpServer control,data;
    bool tdm=false,stuck=false,live=false,concurrent=false,badRequest=false;
    int starts=0,stops=0,muxPhase=0,replyBytes=4100;
    QVector<quint32> commands,writes;

    SimulatedBoard(){
        require(control.listen(QHostAddress::LocalHost,0) && data.listen(QHostAddress::LocalHost,0),"local control and data ports");
        QObject::connect(&data,&QTcpServer::newConnection,&data,[this](){
            auto *sock=data.nextPendingConnection();
            QObject::connect(sock,&QTcpSocket::disconnected,sock,&QObject::deleteLater);
        });
        QObject::connect(&control,&QTcpServer::newConnection,&control,[this](){
            auto *sock=control.nextPendingConnection();
            struct Parser {QByteArray input;quint32 pending=0;};
            auto parser=std::make_shared<Parser>();
            QObject::connect(sock,&QTcpSocket::disconnected,sock,&QObject::deleteLater);
            QObject::connect(sock,&QTcpSocket::readyRead,sock,[this,sock,parser](){
                parser->input+=sock->readAll();
                auto &input=parser->input;
                while(input.size()>=4){
                    if(input.startsWith("ctre")){
                        ++starts;live=true;input.remove(0,4);continue;
                    }
                    if(input.startsWith("stop")){
                        ++stops;live=false;input.remove(0,4);continue;
                    }
                    if(!input.startsWith("spi")){badRequest=true;input.clear();return;}
                    if(input.size()<11)return;
                    bool ok=false;
                    const quint32 word=input.mid(3,8).toUInt(&ok,16);
                    input.remove(0,11);
                    if(!ok){badRequest=true;return;}
                    if(live)concurrent=true;
                    commands.append(word);
                    quint32 miso=parser->pending;parser->pending=0;
                    if(word==(17u<<26)){
                        const quint16 field=tdm?quint16(stuck?0:(muxPhase++%4)*0x1111):quint16(0x3210);
                        parser->pending=word|field;
                    } else if(word==kElecShiftOn || word==kElecShiftOff){
                        tdm=word==kElecShiftOn;
                        writes<<word;
                    } else if(word!=0)badRequest=true;
                    QByteArray reply(replyBytes,'\0');
                    qToLittleEndian<quint32>(3,reply.data());
                    qToLittleEndian<quint32>(miso,reply.data()+8);
                    sock->write(reply.constData(),11);
                    QTimer::singleShot(1,sock,[sock,reply](){sock->write(reply.constData()+11,reply.size()-11);});
                }
            });
        });
    }
};

QPushButton *findButton(QWidget &w,const QString &text){
    for(auto *button:w.findChildren<QPushButton*>())if(button->text()==text)return button;
    throw std::runtime_error("no tab/button");
}

void checkMirrors(CommandCenterMainWindow &w,bool enabled){
    require(w.m_sessionHub->tdmContext()->enabled()==enabled &&
        w.m_pageRt->m_tdmCheckbox->isChecked()==enabled &&
        w.m_pageAnalyzer->m_tdmCheckbox->isChecked()==enabled &&
        w.m_pageSweep->m_tdmCheck->isChecked()==enabled &&
        w.m_pageSpike->m_tdmCheck->isChecked()==enabled &&
        w.m_pageDiagnostics->m_tdm->isChecked()==enabled &&
        w.m_recordingPanel->m_triggerTdmMode==enabled &&
        w.findChild<ActivityMapView*>()->m_tdmDisplay==enabled,
        "one confirmed interpretation reaches every page");
}
}

int tdmHardwareWorkflow(){
    try{
        QCoreApplication::setOrganizationName("NLModeLoopback");
        QCoreApplication::setApplicationName("ModeWorkflow_"+QString::number(QCoreApplication::applicationPid()));
        QTemporaryDir tmp;require(tmp.isValid(),"temporary recording directory");
        SimulatedBoard board;
        ConfigManager config;auto cfg=config.load();
        cfg["Network"]["host"]="127.0.0.1";cfg["Network"]["port"]=QString::number(board.control.serverPort());
        cfg["Network"]["data_port"]=QString::number(board.data.serverPort());
        cfg["Network"]["word_bytes"]="4";cfg["Network"]["wire_profile"]="u32_count20";
        cfg["Signal"]["sampling_rate"]="20000";
        cfg["Recording"]["save_dir"]=tmp.path();cfg["Recording"]["trigger_enabled"]="0";
        cfg["Recording"]["warn_free_space_gb"]="0";
        cfg["Session"]["tdm_enabled"]="0";cfg["Session"]["tdm_phase"]="0";
        cfg["ChipDiagnostics"]["reply_bytes"]="4100";
        cfg["UI"]["theme"]="dark";cfg["UI"]["control_sidebar_visible"]="1";
        require(config.save(cfg),"loopback-only settings");
        CommandCenterMainWindow w;w.setAttribute(Qt::WA_DontShowOnScreen);
        w.resize(1440,900);w.show();QApplication::processEvents();
        findButton(w,QStringLiteral("通道总览"))->click();
        findButton(w,QStringLiteral("实时波形"))->click();
        auto *enable=w.findChild<QPushButton*>("channelModeTdm");
        auto *direct=w.findChild<QPushButton*>("channelModeDirect");
        auto *status=w.findChild<QLabel*>("channelModeStatus");
        auto *toolbar=w.m_sessionToolbar;
        auto *hub=w.m_sessionHub;
        require(enable && direct && status && enable->isEnabled(),"discoverable board controls");
        auto *notice=w.findChild<QLabel*>("tdmEvidenceNotice");
        auto *width=w.findChild<QComboBox*>("wireWordBytes");
        require(notice && width && notice->text().contains("73.7") && notice->text().contains("147.5") &&
                notice->text().contains("1 GiB") && QDir::fromNativeSeparators(enable->toolTip()).contains(tmp.path()+"/tdm_phase_evidence"),
                "storage policy visible before hardware switch");
        width->setCurrentIndex(width->findData(28));
        require(status->text().contains("36.9"),"evidence budget uses packed on-disk format");
        width->setCurrentIndex(width->findData(4));
        checkMirrors(w,false);

        auto *profile=w.m_pageDiagnostics->m_profile;
        profile->setCurrentIndex(profile->findData(12));
        enable->click();
        spin([&]{return !w.m_tdmModeWorker;},"incorrect reply profile rejected");
        require(board.writes.isEmpty() && !w.m_tdmModeUncertain && !hub->tdmContext()->enabled(),"incorrect profile fails before any configuration");
        profile->setCurrentIndex(profile->findData(4100));
        toolbar->runToggleRequested();
        spin([&]{return hub->isConnected() && board.live;},"start baseline receive");

        enable->click();
        require(w.m_tdmModeWorker && !enable->isEnabled() && !hub->isRunning() && !hub->tdmContext()->enabled(),
                "stop stream while waiting, no optimistic software switch");
        spin([&]{return !w.m_tdmModeWorker && hub->isConnected() && board.starts==2;},"confirmed TDM and resumed live");
        require(w.m_verifiedTdmMode==1 && board.tdm && board.writes==QVector<quint32>{kElecShiftOn}, "one verified global enable");
        checkMirrors(w,true);
        require(status->text().contains(QStringLiteral("回读四相")),"confirmed board status");

        require(hub->startRecording(tmp.path(),"tdm_mode_lock"),"recorder interlock fixture");
        require(!direct->isEnabled(),"recording disables hardware switch");
        direct->click();
        require(!w.m_tdmModeWorker && board.writes.size()==1,"no SPI while recording");
        hub->stopRecording();

        w.m_pageRt->m_tdmCheckbox->click();
        require(w.m_tdmModeWorker && w.m_pageRt->m_tdmCheckbox->isChecked(),"other page also waits for hardware");
        spin([&]{return !w.m_tdmModeWorker && hub->isConnected() && board.starts==3;},"confirmed direct and resumed live");
        checkMirrors(w,false);
        require(!board.tdm && w.m_verifiedTdmMode==0 && board.writes.last()==kElecShiftOff,"direct stable nonzero mux selection accepted");

        board.stuck=true;
        enable->click();
        spin([&]{return !w.m_tdmModeWorker;},"unverified MUX fails closed");
        require(!hub->isRunning() && w.m_tdmModeUncertain && !hub->tdmContext()->enabled() && board.starts==3,
                "no commit or resume without four phases");
        toolbar->runToggleRequested();
        require(!hub->isRunning(),"unconfirmed write blocks manual receive");
        board.stuck=false;
        // A single raw mode word in the SPI console uses the same transaction.
        w.m_pageSpi->enqueueExternalCommands("fixture mode command",{QString::number(kElecShiftOn,2).rightJustified(32,'0')});
        spin([&]{return !w.m_tdmModeWorker && w.m_verifiedTdmMode==1;},"recover with verified retry from idle");
        require(!w.m_tdmModeUncertain && !hub->isRunning() && board.starts==3,"idle success does not start acquisition");
        checkMirrors(w,true);

        const auto replayPath=tmp.filePath("readonly_fixture.bin");
        QFile raw(replayPath);
        require(raw.open(QIODevice::WriteOnly) && raw.write(QByteArray(kFrameBytes*8,'\0'))==kFrameBytes*8,"bare BIN for file-mode branch");
        raw.close();
        const auto beforeReplay=board.commands;
        toolbar->replayLoadRequested(replayPath);
        require(hub->isReplaying() && status->text().contains(QStringLiteral("不写板")),"file has separate software-only interpretation");
        direct->click();
        checkMirrors(w,false);
        require(board.commands==beforeReplay && !w.m_tdmModeWorker,"file interpretation sent no hardware command");
        toolbar->replayStopRequested();
        checkMirrors(w,true);
        require(board.writes==QVector<quint32>({kElecShiftOn,kElecShiftOff,kElecShiftOn,kElecShiftOn}) &&
                board.stops==3 && !board.concurrent && !board.badRequest,"only intended global writes; stream owned and stopped before SPI");
        profile->setCurrentIndex(profile->findData(12));board.replyBytes=12;
        direct->click();
        spin([&]{return !w.m_tdmModeWorker && w.m_verifiedTdmMode==0;},"explicit 12-byte framed reply path");
        checkMirrors(w,false);
        require(board.writes.size()==5 && board.writes.last()==kElecShiftOff && !board.badRequest,"small valid replies accepted without extra commands");
        std::printf("PASS: %lld mode writes across ON/OFF/failure/retry; %d receive cycles, %d STOPs; 4100- and 12-byte fragmented replies; no SPI in replay or recording; all views synchronized\n",
                    (long long)board.writes.size(),board.starts,board.stops);
        w.close();return 0;
    }catch(const std::exception &e){
        std::fprintf(stderr,"TDM HARDWARE FIXTURE ERROR: %s\n",e.what());return 1;
    }
}
