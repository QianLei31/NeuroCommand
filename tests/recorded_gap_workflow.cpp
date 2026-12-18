#include <QtCore>
#include <QtNetwork>
#include <atomic>
#include <iostream>
#include <memory>
#include <stdexcept>
#include "core/constants.h"
#include "core/tdm_context.h"
#include "io/matlab_channel_exporter.h"
#include "io/session_recorder.h"
#include "network/data_sorter.h"
#include "network/replay_controller.h"
#include "service/spike_detect_worker.h"
#define private public
#include "service/session_hub.h"
#undef private

namespace {
using namespace ccv2;
constexpr int count = 800, missing = 129, split = 128;
void check(bool ok, const char *why) { if (!ok) throw std::runtime_error(why); }
QByteArray contents(const QString &path) {
    QFile file(path);
    check(file.open(QIODevice::ReadOnly), qPrintable(path));
    return file.readAll();
}
int code(int f, int ch) {
    if (f % 4 == 0) return 0; // Genuine zero samples on a whole slot.
    return 2000 + f % 4 * 64 - ((ch == 7 && f % 4 == 1 && f >= 401 && f < 425) ? 64 : 0);
}
QByteArray block(int first, int end) {
    QByteArray result((end-first)*kFrameBytes, Qt::Uninitialized);
    for(int f=first; f<end; ++f) for(int ch=0; ch<kChannelsTotal; ++ch)
        qToLittleEndian<quint32>((f<<12)|code(f,ch), result.data()+(f-first)*kFrameBytes+ch*4);
    return result;
}
void runCase(int width, bool tagged) {
    QTemporaryDir tmp;
    SessionHub hub;
    hub.m_activeWordBytes=width; hub.m_activeTagged=tagged;
    hub.m_sourceTimeline.setWordBytes(tagged ? 4 : width);
    hub.tdmContext()->setEnabled(true);
    check(hub.startRecording(tmp.path(),"run",split*256*width),"start recording");
    auto ingest=[&](int first,int end,int lost){
        auto bytes=block(first,end);
        if(width==2&&!tagged)
            for(int i=0;i<bytes.size();i+=4) bytes[i+2]=bytes[i+3]=0;
        hub.onChunkLocked(bytes,lost*kFrameBytes,{});
    };
    ingest(0,missing,0);
    hub.m_ingressDroppedFrames.fetch_add(1);
    ingest(missing+1,count,1);
    hub.stopRecording();
    const QDir dir(hub.recordingPath());
    const auto manifest=QJsonDocument::fromJson(contents(dir.filePath("session.json"))).object();
    const auto gaps=manifest["parts"].toArray().at(1).toObject()["gaps"].toArray();
    check(!manifest["complete"].toBool() && gaps.size()==1,"missing recorded ingress gap in part 1");
    check(gaps[0].toObject()["first_frame"].toVariant().toLongLong()==missing-split &&
          gaps[0].toObject()["count"].toVariant().toLongLong()==1,"wrong part-local gap");
    const auto adcDir=tmp.filePath("adc"), tdmDir=tmp.filePath("tdm");
    MatlabChannelExportOptions opts;
    check(MatlabChannelExporter::exportAdcBin(dir.path(),adcDir,20000,opts).ok,"direct export");
    auto mask=contents(QDir(adcDir).filePath("valid_frames_u8.bin"));
    check(mask.size()==count && mask.count(char(0))==1 && !mask[missing] && mask[missing-1],
          "ADC validity must distinguish real zero from padding");
    opts.mode=MatlabExportMode::TdmDemux;
    check(MatlabChannelExporter::exportAdcBin(dir.path(),tdmDir,20000,opts).ok,"TDM export");
    for(int s=0;s<4;++s){
        auto valid=contents(QDir(tdmDir).filePath(QString("tdm_phase%1_valid_u8.bin").arg(s)));
        auto idx=contents(QDir(tdmDir).filePath(QString("tdm_phase%1_frames_i64le.bin").arg(s)));
        auto values=contents(QDir(tdmDir).filePath(QString("ele%1_i32le.bin").arg(28+s,4,10,QChar('0'))));
        check(valid.size()==count/4 && idx.size()==valid.size()*8 && values.size()==valid.size()*4,"phase lengths");
        for(int n=0;n<valid.size();++n){
            int f=4*n+s;
            check(qFromLittleEndian<qint64>(idx.constData()+n*8)==f &&
                  valid[n]==char(f!=missing) &&
                  qFromLittleEndian<qint32>(values.constData()+n*4)==(f==missing?0:code(f,7)),
                  "phase, validity or ADC code changed after missing frame");
        }
    }
    auto queue=std::make_shared<ThreadSafeQueue<QByteArray>>(64);
    ReplayController replay(queue);
    check(replay.open(dir.path(),20000),"open recorded input");
    bool eof=false; QObject::connect(&replay,&ReplayController::finished,[&]{eof=true;});
    replay.play();
    QElapsedTimer timer;timer.start();
    while(!eof && timer.elapsed()<3000){QCoreApplication::processEvents();QThread::msleep(1);}
    check(eof,"replay did not complete");
    auto detectorQueue=std::make_shared<ThreadSafeQueue<QByteArray>>(64);
    int seen=0;
    while(queue->size()){
        QByteArray bytes;StreamBlockInfo info;
        check(queue->pop(bytes,0,nullptr,&info),"read replay");
        for(qint64 f : info.frameIndices){
            if(seen==missing)++seen;
            check(f==seen++,"padding delivered or replay time compressed");
        }
        detectorQueue->push(bytes,false,nullptr,info);
    }
    check(seen==count,"missing replay tail");
    SpikeDetectConfig cfg;cfg.tdmEnabled=cfg.tdmAllPhases=cfg.guardTdmIdentity=true;
    cfg.proc.sampleRate=5000;cfg.proc.spikeLowpassHz=2000;cfg.proc.notchHz=0;
    cfg.proc.absoluteThreshold=true;cfg.proc.absThresholdV=-50e-6;cfg.proc.refractoryMs=10;cfg.inputGain=60;
    SpikeSnippetStore store;store.configure(1024,cfg.preSamples+cfg.postSamples+1,4);
    std::atomic_bool stop{false},fault{false};
    SpikeDetectWorker worker(detectorQueue,&store,&stop,cfg);
    QObject::connect(&worker,&SpikeDetectWorker::phaseFault,[&](const QString&){fault=true;});
    worker.start();timer.restart();
    while(!fault && !store.totalSpikes(29) && timer.elapsed()<1500) QThread::msleep(2);
    stop=true;detectorQueue->wakeAll();worker.wait();
    check(!fault,"declared gap stopped guarded TDM");
    for(int lane=0;lane<1024;++lane)check(store.totalSpikes(lane)==(lane==29?1:0),"false or missing Spike");
}
void splitAndSeek() {
    QTemporaryDir tmp;
    SessionRecorder recorder;SessionMetadata meta;meta.frameOrigin=100;meta.tdmKnown=true;meta.tdmEnabled=true;
    const auto folder=recorder.start(tmp.path(),"split",4*kFrameBytes,meta);
    check(!folder.isEmpty() && recorder.write(block(100,103)) &&
          recorder.write(QByteArray(3*kFrameBytes,0),true) && recorder.write(block(106,112)) &&
          recorder.stop(false,"stream_incomplete",3),"split padding fixture");
    SessionInput input;QString error;
    check(SessionManifest::resolveInput(folder,20000,&input,&error) && input.gaps.size()==2 &&
          input.gaps[0].firstFrame==3 && input.gaps[0].count==1 &&
          input.gaps[1].firstFrame==4 && input.gaps[1].count==2,"gap crossing file rotation");
    auto q=std::make_shared<ThreadSafeQueue<QByteArray>>(8);
    ReplayController replay(q);check(replay.open(folder,20000),"open split recording");
    bool eof=false;QObject::connect(&replay,&ReplayController::finished,[&]{eof=true;});
    replay.seekFrame(5);replay.play();
    QElapsedTimer t;t.start();
    while(!eof && t.elapsed()<3000){QCoreApplication::processEvents();QThread::msleep(2);}
    QByteArray bytes;StreamBlockInfo info;
    check(eof && q->pop(bytes,0,nullptr,&info) && info.firstFrame()==106 &&
          info.recordedGapBefore==1,"seek into a split gap must resume on the next real frame");
}
void displayDrop(bool extraSourceLoss) {
    auto q=std::make_shared<ThreadSafeQueue<QByteArray>>(1);
    auto state=std::make_shared<RealtimeStreamState>();
    state->channels={0};state->metricWindowFrames=1;
    state->buffers[0].enqueue(1.23);
    StreamBlockInfo info;info.frameIndices={0};q->push(block(0,1),true,nullptr,info);
    const int f=extraSourceLoss?2:1;
    info.frameIndices={f};q->push(block(f,f+1),true,nullptr,info);
    std::atomic_bool stop{false};
    DataSorter sorter(q,state,&stop);
    sorter.start(); QElapsedTimer timer;timer.start();
    bool done=false;
    while(!done && timer.elapsed()<2000){
        {QMutexLocker lock(&state->lock);done=state->metricsEpoch>0;}
        QThread::msleep(2);
    }
    stop=true;q->wakeAll();sorter.wait();
    check(done && !state->metrics.isEmpty() && state->metrics[0].displaySkipped &&
          state->metrics[0].packetLoss==extraSourceLoss && state->signalRevision>0 &&
          state->buffers[0].size()==(extraSourceLoss?0:1),"display loss and source loss must stay separate; no joining across gap");
}
}
int recordedGapWorkflow() {
    try {runCase(4,false);runCase(2,false);runCase(2,true);splitAndSeek();displayDrop(false);displayDrop(true);}
    catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
    return 0;
}
