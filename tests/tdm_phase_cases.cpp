#include "service/session_hub.h"
#include "signal/tdm_dc_tracker.h"
#include "core/tdm_context.h"
#include "core/wire_format.h"
#include <QCoreApplication>
#include <QProcess>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QCryptographicHash>
#include <QFile>
#include <QDir>
#include <QElapsedTimer>
#include <QSaveFile>
#include <QtEndian>
#include <iostream>
#include <stdexcept>

namespace {
using namespace ccv2;
void need(bool ok,const char *reason){if(!ok)throw std::runtime_error(reason);}
template<typename F>bool spin(F f,int ms){QElapsedTimer t;t.start();do{QCoreApplication::processEvents();if(f())return true;QThread::msleep(1);}while(t.elapsed()<ms);return false;}
void save(QString path,QJsonObject data){QSaveFile f(path);need(f.open(QIODevice::WriteOnly),"report open");auto b=QJsonDocument(data).toJson();need(f.write(b)==b.size()&&f.commit(),"report write");}
}

bool dcTrackerCase(){
    using namespace ccv2;
    try{
        for(int mode=0;mode<5;++mode){
            TdmDcTracker t(32000);QByteArray frame(1024,'\0');int refs=0,rot=0,unknown=0,updates=0;
            for(int i=0;i<65536;++i){
                const int phase=i%4;for(int c=0;c<256;++c){
                    int s=(mode==1 && i>=32768)?1:0;
                    if(mode==3 && c<128 && i>=32768)s=1;
                    const int drift=(i/512)-64;
                    const int levels[4]={-80,mode==2?drift:-20,80,mode==2?-drift:30};
                    const int value=2000+c+(mode==0?0:levels[(phase-s+4)%4]);
                    qToLittleEndian<quint32>((quint32(i)<<12)|quint32(value),frame.data()+c*4);
                }
                auto r=t.add(frame.constData(),i);if(!r)continue;
                if(i<3839)need(r->state==TdmDcTracker::State::Building,"must build before deciding");
                refs+=r->newReference;rot+=r->rotation;updates+=r->anchorUpdated;
                if(i>=32768 && r->state==TdmDcTracker::State::Unknown)++unknown;
                if(r->rotation)need(r->delta==1&&r->changeWindowFirst==32768,"signed offset and first supporting window");
            }
            if(mode==0)need(refs==0&&unknown>0,"flat four phases must be unknown");
            else if(mode==1)need(refs==1&&rot==1,"single injected rotation, no storm");
            else if(mode==3)need(unknown>0&&rot==0,"split population is not a common rotation");
            else need(refs==1&&updates>0&&rot==0,"local drift/stable negative");
        }
        return true;
    }catch(const std::exception &ex){std::cerr<<ex.what()<<'\n';return false;}
}

bool dcFixtureCase(const QStringList &args){
    using namespace ccv2;
    // args: case selector FOLDER OUT NEW_PYTHON SENDER [cases...]
    if(args.size()<6||QFileInfo::exists(args[3])||!QDir().mkpath(args[3]))return false;
    QDir out(args[3]);QJsonObject results;SessionHub hub;
    quint64 lastGeneration=0;
    try{
        for(auto which:args.mid(6)){
            const bool streamed=which=="drift"; // Do not materialize a second 4.56 GB synthetic recording.
            const QString folder=out.filePath(which);need(QDir().mkpath(folder),"case directory");
            QProcess sender;sender.setProgram(args[4]);sender.setArguments({args[5],args[2],which});sender.start();
            need(spin([&](){return sender.canReadLine();},15000),"loopback fixture ready");
            auto ready=QJsonDocument::fromJson(sender.readLine()).object();const int frames=ready["frames"].toInt();
            const double fs=ready["fs"].toDouble();need(frames>0&&fs>0,"fixture metadata");
            hub.setPhaseEvidenceRoot(folder);bool midEnable=which=="repeat_clean";
            hub.tdmContext()->setEnabled(!streamed&&!midEnable);
            need(hub.setLiveWordBytes(2,true),"D28 profile");
            auto queue=std::make_shared<ThreadSafeQueue<QByteArray>>(1024);hub.addSubscriber(queue);
            need(hub.start("127.0.0.1",ready["control"].toInt(),ready["data"].toInt(),"ctre",fs),"hub start");
            need(spin([&](){return hub.isConnected();},5000),"loopback connection");
            if(midEnable)hub.tdmContext()->setEnabled(true);
            if(!streamed){
                auto initial=hub.phaseEvidenceStatus();need(initial["state"]=="building"&&initial["generation"].toDouble()>lastGeneration,"new session begins building");
                lastGeneration=quint64(initial["generation"].toDouble());
            }
            sender.write("go\n");TdmDcTracker drift(fs);qint64 read=0;int alarms=0,anchors=0,unknown=0,stable=0,links=0,wraps=0;
            quint32 previous=0;bool pairChanged=false;
            QElapsedTimer timer;timer.start();
            while(read<frames && timer.elapsed()<300000){
                QCoreApplication::processEvents();QByteArray b;StreamBlockInfo info;qint64 lost=0;
                if(!queue->pop(b,2,&lost,&info)){need(hub.state()!=SessionHub::State::Error,"phase evidence/transport error");continue;}
                need(!lost&&info.groupedTag20&&b.size()==info.frameIndices.size()*1024,"frame stream/drop");
                for(int i=0;i<info.frameIndices.size();++i,++read){
                    need(info.frameIndices[i]==read,"source index discontinuity");
                    const char *f=b.constData()+1024*i;quint32 count=qFromLittleEndian<quint32>(f)>>12;
                    if(read){need(((count-previous)&0xfffffu)==1,"unexpected count");if(count<previous)++wraps;}previous=count;
                    if(streamed){auto r=drift.add(f,read);if(r){alarms+=r->rotation;anchors+=r->newReference;unknown+=r->state==TdmDcTracker::State::Unknown;
                        stable+=r->state==TdmDcTracker::State::Stable;links+=r->anchorUpdated;}}
                }
                if(!streamed&&!pairChanged&&read>frames/3){
                    auto before=hub.phaseEvidenceStatus()["generation"];hub.tdmContext()->setPair02(!hub.tdmContext()->pair02());
                    auto dummy=std::make_shared<ThreadSafeQueue<QByteArray>>(2);hub.addSubscriber(dummy);hub.removeSubscriber(dummy);
                    need(before==hub.phaseEvidenceStatus()["generation"],"page/view re-established reference");pairChanged=true;
                }
            }
            need(read==frames,"fixture frame count/timeout");
            need(spin([&](){return sender.canReadLine();},10000),"sender hash");auto sent=QJsonDocument::fromJson(sender.readLine()).object();
            hub.stop();hub.removeSubscriber(queue);sender.waitForFinished(3000);
            QJsonObject result{{"frames",frames},{"fs",fs},{"counter_wraps",wraps},{"counter_errors",0},{"source_sha256",sent["sha256"]},
                {"full_native_raw_evidence",!streamed},{"physical_identity","unknown"}};
            QJsonArray events;
            if(streamed){
                result["scope"]="full generated stream through live SocketReceiver2/SessionHub subscriber and production TdmDcTracker; no evidence writer for this case";
                result["anchors"]=anchors;result["unknown_windows"]=unknown;result["stable_windows"]=stable;result["anchor_updates"]=links;
                result["rotation_alarms"]=alarms;results[which]=result;save(out.filePath("results.json"),results);
                need(alarms==0&&anchors>0&&links>0,"drift false alarm/unusable");
            }else{
                auto sessions=QDir(folder).entryList({"TDM_*"},QDir::Dirs|QDir::NoDotAndDotDot);need(sessions.size()==1,"one evidence session per interval");
                QDir evidence(QDir(folder).filePath(sessions.first()));SessionManifestData m;QString err;
                need(SessionManifest::read(evidence.path(),&m,&err)&&m.complete&&m.totalFrames==frames&&m.metadata.frameOrigin==0,"RAW from first complete frame");
                QCryptographicHash hash(QCryptographicHash::Sha256);for(const auto &p:m.parts){QFile f(evidence.filePath(p.fileName));need(f.open(QIODevice::ReadOnly)&&hash.addData(&f),"hash evidence");}
                need(QString::fromLatin1(hash.result().toHex())==sent["sha256"].toString(),"native raw retention changed a byte");
                QFile log(evidence.filePath("phase_events.jsonl"));need(log.open(QIODevice::ReadOnly),"event log");QJsonObject end;
                while(!log.atEnd()){auto s=QJsonDocument::fromJson(log.readLine()).object();need(s["physical_identity"]=="unknown","physical identity misrepresented");
                    if(s["kind"]=="session_end")end=s;
                    if(s["kind"]=="relative_reference"){++anchors;if(!result.contains("first_reference_decision"))result["first_reference_decision"]=s["decision_frame"];}
                    if(s["kind"]=="rotation_alarm")events.append(s);
                }
                result["end"]=end;result["events"]=events;result["anchors"]=anchors;result["evidence"]=evidence.path();
                result["raw_sha256_matches_sender"]=true;results[which]=result;save(out.filePath("results.json"),results);
                need(end["transport_faults"].toDouble()==0&&end["received_frames"].toInt()==frames,"complete counter-independent result");
                if(which=="weak")need(!anchors&&end["unknown_windows"].toInt()>0&&events.isEmpty(),"weak input forced classification");
                else if(which=="rotate"||which=="historic"){
                    const QList<int> targets=which=="historic"?QList<int>{269296}:QList<int>{196608,327680};
                    need(events.size()==targets.size(),"rotation count differs from expected; inspect results");
                    for(int i=0;i<targets.size();++i){auto s=events[i].toObject();need(std::abs(s["source_frame"].toInt()-targets[i])<=1024 &&
                        s["delta"].toInt()==(which=="historic"?3:i==0?1:2),"rotation timing/direction differs");}
                }else need(anchors>0&&events.isEmpty(),"clean negative");
            }
            result["pass"]=true;results[which]=result;save(out.filePath("results.json"),results);
            std::cout<<"PASS "<<which.toStdString()<<" frames="<<frames<<" alarms="<<events.size()<<std::endl;
        }return !results.isEmpty();
    }catch(const std::exception &e){results["failure"]=e.what();save(out.filePath("results.json"),results);std::cerr<<e.what()<<std::endl;return false;}
}
