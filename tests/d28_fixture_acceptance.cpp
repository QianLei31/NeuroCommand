#include "core/wire_format.h"
#include "core/app_version.h"
#include "service/session_hub.h"
#include "network/replay_controller.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QSaveFile>
#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonDocument>
#include <QTcpServer>
#include <QTcpSocket>
#include <array>
#include <iostream>
#include <stdexcept>

namespace {
using namespace ccv2;
using Hash=QCryptographicHash;
void require(bool ok, const char *reason){if(!ok)throw std::runtime_error(reason);}
template<class F> bool spin(F f,int limit){
    QElapsedTimer t;t.start(); do {QCoreApplication::processEvents();if(f())return true;QThread::msleep(1);}while(t.elapsed()<limit);return false;
}
QString digest(Hash &h){return QString::fromLatin1(h.result().toHex());}
QJsonArray codes(const char *frame){QJsonArray a;for(int c=0;c<256;++c)a.append(int(qFromLittleEndian<quint32>(frame+4*c)&4095u));return a;}
using Queue=ThreadSafeQueue<QByteArray>;

// Only consume canonical words actually delivered by the application; this
// verifier has no implementation of the wire tag decoder.
struct Measurement {
    Hash adc{Hash::Sha256},cnt{Hash::Sha256};
    std::array<std::unique_ptr<Hash>,256> per;
    QMap<int,QJsonObject> expected;
    QJsonArray checkpoints,wraps;
    qint64 n=0;
    quint32 first=0,last=0;
    Measurement(const QJsonObject &g){for(auto &h:per)h=std::make_unique<Hash>(Hash::Sha256);
        for(auto v:g.value("checkpoints").toArray()){auto c=v.toObject();expected.insert(c.value("index").toInt(),c);}}
    void drain(Queue &q){
        QByteArray block;StreamBlockInfo info;qint64 dropped=0;
        while(q.pop(block,0,&dropped,&info)){
            require(!dropped&&info.valid()&&info.wordBytes==2&&info.groupedTag20,"invalid subscriber metadata/drop");
            const int k=info.frameIndices.size();require(block.size()==k*1024,"canonical block size");
            QByteArray a(k*512,Qt::Uninitialized),t(k*4,Qt::Uninitialized),column(k*2,Qt::Uninitialized);
            char *ad=a.data(),*ct=t.data(),*col=column.data();
            for(int f=0;f<k;++f,++n){const char *frame=block.constData()+1024*f;
                const quint32 counter=qFromLittleEndian<quint32>(frame)>>12;
                require(info.frameIndices[f]==n,"source index mismatch");
                if(n==0)first=counter;else {require(((counter-last)&0xfffffu)==1,"counter discontinuity");if(counter<last)wraps.append(double(n));}
                last=counter;qToLittleEndian(counter,ct+4*f);
                for(int c=0;c<256;++c){auto w=qFromLittleEndian<quint32>(frame+4*c);
                    require((w>>12)==counter,"intra-frame counter mismatch");
                    qToLittleEndian<quint16>(quint16(w&4095u),ad+512*f+2*c);}
                if(expected.contains(int(n))){auto cp=QJsonObject{{"index",int(n)},{"counter",int(counter)},{"adc",codes(frame)}};
                    require(cp==expected.value(int(n)),"golden checkpoint mismatch");checkpoints.append(cp);}
            }
            adc.addData(a);cnt.addData(t);
            for(int c=0;c<256;++c){for(int f=0;f<k;++f)memcpy(col+2*f,ad+512*f+2*c,2);
                per[c]->addData(column);}
        }
    }
    QJsonObject finish(const QJsonObject &g){
        QJsonArray channels;for(auto &h:per)channels.append(digest(*h));
        QJsonObject r{{"frames",double(n)},{"adc_codes",double(n*256)},{"first_counter",int(first)},{"last_counter",int(last)},
            {"wrap_frame_indices",wraps},{"adc_sha256",digest(adc)},{"counter_sha256",digest(cnt)},{"channel_adc_sha256",channels},{"checkpoints",checkpoints}};
        for(const char *key:{"frames","first_counter","last_counter","wrap_frame_indices","adc_sha256","counter_sha256","channel_adc_sha256","checkpoints"})
            require(r.value(key)==g.value(key),key);
        r["pass"]=true;return r;
    }
};
}

bool d28Acceptance(const QString &raw,const QString &golden,const QString &output){
    using namespace ccv2;
    if(raw.isEmpty()||golden.isEmpty()||output.isEmpty()||QFileInfo::exists(output)||!QDir().mkpath(output))return false;
    QDir out(output);
    QJsonObject report{{"version",appVersionDisplay()},{"source",QFileInfo(raw).absoluteFilePath()},{"golden",golden},
        {"hardware_access",false},{"transport","localhost duplex TCP / ctre / real SocketReceiver2 and SessionHub"},
        {"recording","RecordingWorker -> SessionRecorder native split BIN"},{"replay","ReplayController -> SessionHub subscriber"}};
    auto save=[&](){QSaveFile f(out.filePath("acceptance.json"));require(f.open(QIODevice::WriteOnly),"report open");auto b=QJsonDocument(report).toJson();require(f.write(b)==b.size()&&f.commit(),"report commit");};
    try{
        QFile gf(golden);require(gf.open(QIODevice::ReadOnly),"golden open");auto gb=gf.readAll();auto g=QJsonDocument::fromJson(gb).object();
        report["golden_sha256"]=QString::fromLatin1(Hash::hash(gb,Hash::Sha256).toHex());
        const int frames=g["frames"].toInt();const double fs=g["fs_Hz"].toDouble();
        require(frames==1024000&&g["channel_adc_sha256"].toArray().size()==256&&fs>0,"wrong fixture");
        QFile input(raw);require(input.open(QIODevice::ReadOnly)&&input.size()==qint64(frames)*512,"raw size/open");
        QTcpServer ctrl,data;require(ctrl.listen(QHostAddress::LocalHost,0)&&data.listen(QHostAddress::LocalHost,0),"listen");
        QTcpSocket *stream=nullptr;QByteArray command;
        QObject::connect(&ctrl,&QTcpServer::newConnection,&ctrl,[&](){auto *s=ctrl.nextPendingConnection();QObject::connect(s,&QTcpSocket::readyRead,&ctrl,[&,s](){command+=s->readAll();});});
        QObject::connect(&data,&QTcpServer::newConnection,&data,[&](){stream=data.nextPendingConnection();});
        SessionHub hub;auto q=std::make_shared<Queue>(4096);hub.addSubscriber(q);
        require(hub.setLiveWordBytes(2,true)&&hub.start("127.0.0.1",ctrl.serverPort(),data.serverPort(),"ctre",fs),"live start");
        require(spin([&](){return stream&&command=="ctre"&&hub.isConnected();},5000),"dual connection/command");
        require(hub.startRecording(output,"recorded",131071LL*512),"start production recorder");
        Measurement live(g); Hash source(Hash::Sha256);
        const int sizes[]{1,3,509,8191,17,65537,32769,262143};int writes=0;
        QElapsedTimer clock;clock.start();
        require(spin([&](){live.drain(*q);
            const qint64 target=qMin(input.size(),qint64((clock.elapsed()+1)*fs/1000)*512);
            while(input.pos()<target&&stream->bytesToWrite()<1048576){
                auto block=input.read(qMin(qint64(sizes[writes%8]),input.size()-input.pos()));
                require(!block.isEmpty()&&stream->write(block)==block.size(),"source read/TCP send");source.addData(block);++writes;
                if(writes<4)break;
            }
            return live.n==frames&&hub.recordedBytes()==input.size();
        },180000),"full live capture timed out");
        const auto stats=hub.statistics();report["live"]=live.finish(g);report["tcp_writes"]=writes;report["source_sha256"]=digest(source);
        require(report["source_sha256"]==g["raw_sha256"]&&stats.receivedBytes==input.size(),"wire SHA/bytes received");
        hub.stop();auto recorded=hub.recordingPath();QString error;SessionManifestData manifest;
        require(SessionManifest::read(recorded,&manifest,&error)&&manifest.metadata.groupedTag20&&manifest.complete&&manifest.integrity.clean(),"manifest integrity");
        Hash disk(Hash::Sha256);qint64 bytes=0;for(const auto &part:manifest.parts){QFile f(QDir(recorded).filePath(part.fileName));require(f.open(QIODevice::ReadOnly)&&f.size()==part.frames*512,"part size");bytes+=f.size();require(disk.addData(&f),"part hash");}
        require(bytes==input.size()&&digest(disk)==g["raw_sha256"].toString(),"native recording SHA");
        report["record"]=QJsonObject{{"pass",true},{"path",recorded},{"bytes",double(bytes)},{"parts",manifest.parts.size()},{"frames",double(manifest.totalFrames)},{"sha256",digest(disk)},
            {"ingress_drops",double(manifest.ingressDroppedFrames)},{"record_drops",double(manifest.recordingDroppedFrames)}};save();
        SessionHub player;auto pq=std::make_shared<Queue>(4096);player.addSubscriber(pq);
        require(player.startReplay(recorded,1)&&player.activeTagged()&&player.sampleRate()==fs,"session auto format");
        Measurement playback(g);player.replayTogglePlay();
        require(spin([&](){playback.drain(*pq);return playback.n==frames;},180000),"full session replay timed out");
        player.stop();report["replay"]=playback.finish(g);save();
        QJsonArray seeks;
        auto sq=std::make_shared<Queue>(64);ReplayController seek(sq);
        require(seek.open(raw,fs,2,true)&&seek.totalFrames()==frames,"bare replay");
        for(int idx:{524288,0,15,512000,524287,524289,1023999}){
            seek.seekFrame(idx);seek.play();QByteArray b;StreamBlockInfo pos;
            require(spin([&](){return sq->pop(b,0,nullptr,&pos);},60000),"seek timeout");seek.pause();
            require(pos.firstFrame()==idx&&pos.groupedTag20,"seek source index/profile");
            const auto expected=live.expected.value(idx);require(codes(b.constData())==expected["adc"].toArray()&&
                int(qFromLittleEndian<quint32>(b.constData())>>12)==expected["counter"].toInt(),"seek ADC/counter");
            seeks.append(QJsonObject{{"index",idx},{"counter",expected["counter"]},{"all_256_adc_match",true}});
        }
        report["bare_seek"]=seeks;report["pass"]=true;save();std::cout<<"PASS "<<qPrintable(out.filePath("acceptance.json"))<<'\n';return true;
    }catch(const std::exception &ex){report["pass"]=false;report["error"]=ex.what();save();std::cerr<<"FAIL "<<ex.what()<<'\n';return false;}
}
