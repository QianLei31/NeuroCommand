#include "service/session_hub.h"
#include "core/wire_format.h"
#include "network/replay_controller.h"
#include "network/socket_receiver2.h"
#include "network/timestamp_checker.h"
#include "io/matlab_channel_exporter.h"
#include <QCoreApplication>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QDir>
#include <QtEndian>
#include <iostream>

namespace {
template<typename F> bool until(F predicate, int ms=4000) {
    QElapsedTimer t; t.start();
    do { QCoreApplication::processEvents(); if (predicate()) return true; QThread::msleep(2); } while (t.elapsed()<ms);
    return false;
}
}

// Acknowledge every two-frame socket read before sending the next fragment,
// so TCP coalescing cannot make a per-read queue look well batched.
bool packedIngressProbe() {
    using namespace ccv2;
    QTcpServer server;
    if(!server.listen(QHostAddress::LocalHost,0))return false;
    auto q=std::make_shared<ThreadSafeQueue<QByteArray>>(256);
    std::atomic_bool stop{false};std::atomic_int bytesRead{0};
    SocketReceiver2 rx("127.0.0.1",server.serverPort(),q,&stop);
    rx.setWireWordBytes(2);
    QObject::connect(&rx,&SocketReceiver2::bytesReceived,&rx,[&](int n){bytesRead+=n;},Qt::DirectConnection);
    rx.start();
    bool ok=until([&](){return server.hasPendingConnections();});
    auto *s=server.nextPendingConnection();
    constexpr int frames=1025,wireFrame=512;
    QByteArray wire(frames*wireFrame,Qt::Uninitialized);
    for(int i=0;i<wire.size();++i)wire[i]=char(i*7+i/512);
    for(int off=0;ok && off<wire.size();off+=2*wireFrame){
        const int n=qMin(2*wireFrame,int(wire.size())-off);
        ok=s && s->write(wire.constData()+off,n)==n;
        if(!ok)break;
        s->flush();QElapsedTimer t;t.start();
        while(bytesRead.load()<off+n && t.elapsed()<500)QThread::yieldCurrentThread();
        ok=bytesRead.load()==off+n;
    }
    QByteArray got,block;int chunks=0,biggest=0;
    ok=ok && until([&](){
        while(q->pop(block,0)){got+=block;++chunks;biggest=qMax(biggest,int(block.size()/1024));}
        return got.size()>=frames*1024;
    },150);
    stop=true;
    if(s)s->abort();
    rx.wait();
    std::cout<<"packed ingress: 513 reads, "<<chunks<<" queued blocks, largest "<<biggest
             <<" frames, "<<got.size()/1024<<" frames delivered before stop\n";
    return ok && got==expandWireWords(wire,2,false) && biggest<=64 && chunks<128;
}

bool wireFormatCase(int width, bool dual, bool tagged) {
    using namespace ccv2;
    auto check=[](bool ok, const char *why){ if(!ok) std::cerr<<"FAIL: "<<why<<'\n'; return ok; };
    // Build the expected wire stream independently of the application's codec.
    const int n=width==2 ? 193 : 192, fb=256*width;
    QByteArray wire, expected;
    for (int f=0;f<n;++f) for (int c=0;c<256;++c) {
        const quint32 counter=((tagged?0xffff0:14)+f)&(width==2&&!tagged?15u:0xfffffu);
        const quint32 w=(counter<<12)|((f*71+c*37)&4095);
        const quint32 packed=tagged?((w&4095u)|((((0xa5d00000u|counter)>>(4*(c%8)))&15u)<<12)):w;
        for(int b=0;b<4;++b){expected+=char(w>>(8*b));if(b<width)wire+=char(packed>>(8*b));}
    }
    QTemporaryDir dir; QTcpServer control,data;
    if (!control.listen(QHostAddress::LocalHost,0) || (dual&&!data.listen(QHostAddress::LocalHost,0)))return false;
    QTcpSocket *stream=nullptr; QByteArray command;
    QObject::connect(&control,&QTcpServer::newConnection,&control,[&](){
        auto *s=control.nextPendingConnection();
        if(!dual)stream=s;
        QObject::connect(s,&QTcpSocket::readyRead,&control,[&,s](){command+=s->readAll();});
    });
    QObject::connect(&data,&QTcpServer::newConnection,&data,[&](){stream=data.nextPendingConnection();});
    SessionHub hub; auto q=std::make_shared<ThreadSafeQueue<QByteArray>>(256);
    hub.addSubscriber(q);
    if(!hub.setLiveWordBytes(width,tagged)||!hub.start("127.0.0.1",control.serverPort(),dual?data.serverPort():control.serverPort(),dual?"ctre":"ctread",8000))return false;
    if(!until([&](){return stream&&command==(dual?"ctre":"ctread")&&hub.isConnected();}))return false;
    if(!check(!hub.setLiveWordBytes(6-width),"active acquisition locks width") || !hub.startRecording(dir.path(),"session",fb*17+7))return false;
    const QByteArray send=wire+QByteArray(1,'x');
    int offset=0;
    for(int len:{1,2,509,3,1023,5,int(send.size())}){
        const auto block=send.mid(offset,len);offset+=block.size();stream->write(block);stream->flush();
        until([](){return false;},9);
    }
    QByteArray got; bool intact=true; qint64 frame=0;
    if(!until([&](){QByteArray block; StreamBlockInfo info;
        while(q->pop(block,0,nullptr,&info)){intact &= info.wordBytes==width && info.groupedTag20==tagged;for(auto index:info.frameIndices)intact &= index==frame++;got+=block;}
        return got.size()>=expected.size();}))return check(false,"live receive completeness");
    if(!check(intact && frame==n && got==expected,"every live channel, counter, endian and source coordinate"))return false;
    hub.stop();
    const QString path=hub.recordingPath(); SessionManifestData m; QString err;
    if(!SessionManifest::read(path,&m,&err))return check(false,qPrintable(err));
    if(!check(m.metadata.wordBytes==width && m.metadata.groupedTag20==tagged && m.complete && m.totalFrames==n && m.totalBytes==wire.size() && m.parts.size()>1,"manifest, integrity, byte accounting and rotations"))return false;
    QByteArray disk;
    for(const auto &part:m.parts){QFile f(QDir(path).filePath(part.fileName));if(!f.open(QIODevice::ReadOnly))return false;disk+=f.readAll();if(part.bytes!=part.frames*fb)return false;}
    if(!check(disk==wire,"BIN round-trip: byte-identical to live wire excluding incomplete tail"))return false;
    auto q2=std::make_shared<ThreadSafeQueue<QByteArray>>(256); ReplayController replay(q2);
    if(!replay.open(path,1,6-width)||replay.wordBytes()!=width||replay.totalFrames()!=n)return check(false,"manifest overrides conflicting fallback");
    replay.seekFrame(31);replay.play();QByteArray tail; qint64 next=31;intact=true;
    if(!until([&](){QByteArray block;StreamBlockInfo info;while(q2->pop(block,0,nullptr,&info)){intact &= info.wordBytes==width && info.groupedTag20==tagged;for(auto index:info.frameIndices)intact &= index==next++;tail+=block;}return tail.size()>=(n-31)*1024;}))return false;
    if(!check(intact && tail==expected.mid(31*1024),"seek across multiple files with wraparound"))return false;
    QFile bare(dir.filePath("bare.bin"));if(!bare.open(QIODevice::WriteOnly)||bare.write(send)!=send.size())return false;bare.close();
    if(!replay.open(bare.fileName(),8000,width,tagged)||replay.totalFrames()!=n||replay.warning().isEmpty())return check(false,"bare file, explicit width and tail handling");
    if(tagged && dual) {
        // Negative cases run through production readers, not just the tag helper.
        for(int defect=0;defect<2;++defect) {
            QByteArray broken=wire.left(512*2);
            if(defect==0) for(int g=0;g<32;++g) broken[(g*8+7)*2+1]^=char(0x10); // bad common prefix
            else broken[(31*8)*2+1]^=char(0x10); // wrong low counter nibble in last copy
            QFile corrupt(dir.filePath(QStringLiteral("bad%1.bin").arg(defect)));
            if(!corrupt.open(QIODevice::WriteOnly)||corrupt.write(broken)!=broken.size())return false;
            corrupt.close();
            bool failed=false; ReplayController reader(q2); q2->clear();
            QObject::connect(&reader,&ReplayController::errorOccurred,&reader,[&](const QString &){failed=true;});
            if(!reader.open(corrupt.fileName(),8000,2,true))return false;
            reader.play();
            if(!check(until([&](){return failed;}) && q2->size()==0,"bad D28 tag rejected at playback"))return false;
            failed=false;reader.seekFrame(1);
            if(!check(until([&](){return failed;}),"corrupt prefix rejected during seek indexing"))return false;
            command.clear();stream=nullptr;
            if(!hub.start("127.0.0.1",control.serverPort(),data.serverPort(),"ctre",8000))return false;
            if(!until([&](){return stream&&command=="ctre"&&hub.isConnected();}))return false;
            stream->write(broken);stream->flush();
            if(!check(until([&](){return hub.state()==SessionHub::State::Error;}) && hub.statistics().distributedFrames==0,"bad D28 tag fails live reception"))return false;
        }
    }
    if(width==2 && !dual && !tagged){
        if(!check(packedIngressProbe(),"packed small reads coalesced; complete tail delivered while connected"))return false;
        MatlabChannelExportOptions opts;opts.bareWordBytes=2;
        auto exported=MatlabChannelExporter::exportAdcBin(bare.fileName(),dir.filePath("export"),8000,opts);
        if(!check(exported.ok && exported.frameCount==n,"packed export"))return false;
        QFile ch(dir.filePath("export/ch239_i32le.bin"));if(!ch.open(QIODevice::ReadOnly))return false;
        auto values=ch.readAll();if(values.size()!=n*4)return false;
        for(int f=0;f<n;++f)if(qFromLittleEndian<quint32>(values.constData()+4*f)!=quint32((f*71+239*37)&4095))return check(false,"export ADC values");
        TimestampContinuityAnalyzer ts;ts.setWordBytes(2);ts.reset(1);ts.process(expected);
        if(!check(ts.stats().discontinuities==0 && ts.stats().intraFrameMismatchFrames==0,"normal 4-bit wrap"))return false;
        ts.reset(1);auto bad=expected.left(1024)+expected.mid(2*1024,1024);bad[1024+7*4+1]^=char(0x10);
        ts.process(bad);
        if(!check(ts.stats().estimatedMissingFrames==1&&ts.stats().intraFrameMismatchFrames==1,"gap and within-frame mismatch"))return false;
        ts.reset(1);ts.process(expected.left(1024)+expected.mid(17*1024,1024));
        if(!check(!ts.stats().discontinuities,"loss of 16 frames is not observable from 4 bits"))return false;
    }
    return true;
}
