#include "service/tdm_phase_session.h"
#include "signal/tdm_dc_tracker.h"
#include "io/session_recorder.h"
#include "core/wire_format.h"
#include <QDir>
#include <QFile>
#include <QDateTime>
#include <QJsonDocument>
#include <QElapsedTimer>
#include <QtEndian>

namespace ccv2 {
TdmPhaseSession::TdmPhaseSession(QString root,SessionMetadata meta,quint64 epoch,quint64 generation)
    :m_root(std::move(root)),m_meta(std::move(meta)),m_epoch(epoch),m_generation(generation){}
void TdmPhaseSession::enqueue(const QByteArray &data,const StreamBlockInfo &info,qint64 dropped){
    if(m_stop)return;
    if(!m_queue.push({data,info,dropped},false)){
        m_incomplete=true;m_stop=true;m_queue.wakeAll();
        emit failed(m_generation,QStringLiteral("TDM原始留档队列已满，停止采集；留档不完整"));
    }
}
void TdmPhaseSession::finish(bool complete){if(!complete)m_incomplete=true;m_stop=true;m_queue.wakeAll();}
void TdmPhaseSession::run(){
    using State=TdmDcTracker::State;
    TdmDcTracker tracker(m_meta.sampleRate);
    SessionRecorder recorder;QFile journal,windows;QString folder,reason="stopped";
    qint64 origin=-1,next=-1,fileFrames=0,transportFaults=0,evicted=0;
    bool haveCount=false,known=m_meta.wordBytes==2;quint32 prev=0,firstCounter=0; int wraps=0,alarms=0;
    std::array<qint64,4> counts{};
    const quint32 mask=m_meta.wordBytes==2&&!m_meta.groupedTag20?15u:0xfffffu;
    QString lastState;QElapsedTimer clock,uiClock;clock.start();uiClock.start();
    SessionIntegrity integrity;
    auto publish=[&](QJsonObject o,bool log){
        o["epoch"]=double(m_epoch);o["generation"]=double(m_generation);o["evidence_dir"]=folder;
        o["physical_identity"]="unknown";o["transport_faults"]=double(transportFaults);o["counter_observed"]=known&&haveCount;
        o["rotation_events"]=alarms;o["sample_rate_hz"]=m_meta.sampleRate;o["source_origin"]=double(origin);
        if(log){const auto bytes=QJsonDocument(o).toJson(QJsonDocument::Compact)+'\n';
            if(journal.write(bytes)!=bytes.size()||!journal.flush()){m_incomplete=true;reason="journal_write_failed";return false;}}
        emit updateReady(m_generation,o);uiClock.restart();return true;
    };
    while(!m_stop || m_queue.size()){
        Batch batch;if(!m_queue.pop(batch,50))continue;
        if(folder.isEmpty()){
            origin=batch.info.firstFrame();m_meta.frameOrigin=origin;
            if(SessionRecorder::freeSpaceBytes(m_root)<(1LL<<30)){reason="low_disk_space";m_incomplete=true;break;}
            const auto name=QStringLiteral("TDM_%1_g%2").arg(QDateTime::currentDateTimeUtc().toString("yyyyMMdd_HHmmss_zzz")).arg(m_generation);
            folder=recorder.start(m_root,name,2LL<<30,m_meta);
            if(folder.isEmpty()){reason="raw_open_failed";m_incomplete=true;break;}
            journal.setFileName(QDir(folder).filePath("phase_events.jsonl"));
            if(!journal.open(QIODevice::WriteOnly|QIODevice::NewOnly)){reason="journal_open_failed";m_incomplete=true;break;}
            windows.setFileName(QDir(folder).filePath("phase_windows.csv"));
            if(!windows.open(QIODevice::WriteOnly|QIODevice::NewOnly)||windows.write("source_first,source_last,state,segment,offset,usable,voters,support,banks\n")<0){reason="window_log_failed";m_incomplete=true;break;}
            if(!publish({{"state","building"},{"kind","session_start"},{"first_frame",double(origin)},{"physical_phase0_known",false}},true))break;
        }
        if(clock.elapsed()>1000){clock.restart();if(SessionRecorder::freeSpaceBytes(folder)<(1LL<<30)){reason="low_disk_space";m_incomplete=true;break;}}
        // Archive every complete delivered frame, including startup, unknown
        // spans and the alarm window. No phase remapping or invented padding.
        if(!recorder.write(batch.bytes)){reason="raw_write_failed";m_incomplete=true;break;}
        evicted+=batch.dropped;
        for(int i=0;i<batch.info.frameIndices.size();++i,++fileFrames){
            const char *frame=batch.bytes.constData()+i*1024;const auto index=batch.info.frameIndices[i];
            const quint32 counter=qFromLittleEndian<quint32>(frame)>>12;
            const quint32 delta=(counter-prev)&mask;
            if(!fileFrames)firstCounter=counter;if(haveCount&&delta==1&&counter<prev)++wraps;
            bool mismatch=false;for(int c=1;c<256;++c)if((qFromLittleEndian<quint32>(frame+4*c)>>12)!=counter){mismatch=true;break;}
            bool counterFault=haveCount&&known&&delta!=1;
            if(haveCount&&delta==1)known=true;
            bool gap=(next>=0&&index!=next)||(i==0&&batch.dropped>0);
            if(gap||mismatch||counterFault){
                ++transportFaults;
                if(mismatch)++integrity.intraFrameMismatchFrames;
                if(counterFault){if(delta==0)++integrity.repeatedFrames;else ++integrity.irregularJumps;}
                if(gap&&next>=0&&index>next)integrity.upstreamMissingFrames+=index-next;
                tracker.discontinuity();lastState.clear();
                if(!publish({{"state","unknown"},{"kind","transport_boundary"},{"source_frame",double(index)},{"raw_frame",double(fileFrames)},{"counter",int(counter)}},true))break;
            }
            prev=counter;haveCount=true;next=index+1;
            if(mismatch)continue;
            auto result=tracker.add(frame,index);if(!result)continue;
            auto &r=*result;
            const QString state=r.state==State::Building?"building":r.state==State::Unknown?"unknown":r.state==State::Shifted?"shifted":"relative_stable";
            if(r.rotation)++alarms;
            ++counts[size_t(r.state)];
            const QByteArray csv=QByteArray::number(r.windowFirst)+','+QByteArray::number(r.windowLast)+','+state.toUtf8()+','+QByteArray::number(r.segment)+','+QByteArray::number(r.offset)+','+QByteArray::number(r.usable)+','+QByteArray::number(r.voters)+','+QByteArray::number(r.support)+','+QByteArray::number(r.banks)+'\n';
            if(windows.write(csv)!=csv.size()){m_incomplete=true;reason="window_log_failed";break;}
            const bool log=state!=lastState||r.rotation||r.newReference||r.anchorUpdated;
            if(log||uiClock.elapsed()>=250){
                const qint64 eventFrame=r.rotation?r.changeWindowFirst:r.windowFirst;
                if(!publish({{"kind",r.rotation?"rotation_alarm":r.newReference?"relative_reference":r.anchorUpdated?"local_anchor":"status"},
                    {"state",state},{"source_frame",double(eventFrame)},{"time_s",(eventFrame-origin)/m_meta.sampleRate},
                    {"raw_frame",double(fileFrames-(index-eventFrame))},{"decision_frame",double(index)},
                    {"offset",r.offset},{"delta",r.delta},{"segment",r.segment},{"usable",r.usable},{"voters",r.voters},{"support",r.support},{"banks",r.banks}},log))break;
            }
            lastState=state;
        }
        if(reason!="stopped")break;
    }
    if(!folder.isEmpty()){
        if(windows.isOpen()&&!windows.flush()){reason="window_log_failed";m_incomplete=true;}
        if(journal.isOpen())publish({{"kind","session_end"},{"state","stopped"},{"received_frames",double(fileFrames)},{"first_counter",int(firstCounter)},{"last_counter",int(prev)},{"wraps",wraps},{"building_windows",double(counts[0])},{"unknown_windows",double(counts[1])},{"stable_windows",double(counts[2])},{"shifted_windows",double(counts[3])},{"reason",reason}},true);
        if(!recorder.stop(!m_incomplete&&transportFaults==0,reason,evicted,0,integrity)){m_incomplete=true;reason="raw_finalize_failed";}
    }
    if(reason!="stopped")emit failed(m_generation,QStringLiteral("TDM留档失败：%1").arg(reason));
}
}
