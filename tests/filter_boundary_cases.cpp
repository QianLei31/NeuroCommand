#include <QtWidgets>
#include <QtNetwork>
#include <cmath>
#include <iostream>
#include "config/config_manager.h"
#include "core/network_state.h"
#include "core/tdm_context.h"
#include "signal/spike_filter.h"
#include "service/session_hub.h"
#include "service/spike_detect_worker.h"
#include "signal/overlay_slot_preview.h"
#include "theme/theme_manager.h"
#define private public
#include "ui/sweep_plot_panel.h"
#include "ui/spike_panel.h"
#include "ui/widgets/sweep_waveform_view.h"
#undef private

using namespace ccv2;
static void requireFilter(bool ok,const char *s){if(!ok)throw std::runtime_error(s);}
static bool waitFilter(std::function<bool()> ready,int timeout=5000){
    QElapsedTimer t;t.start();
    do{QApplication::processEvents();if(ready())return true;QThread::msleep(2);}while(t.elapsed()<timeout);
    return false;
}
static void equivalent(){
    for(auto band:{std::pair{300.,6000.},std::pair{1000.,1500.}}){
        const double fs=20000;OpenEphysBandpass wrapped(fs,band.first,band.second);
        OpenEphysBandpass::Filter upstream(1);
        Dsp::Params p;p[0]=fs;p[1]=2;p[2]=(band.first+band.second)/2;p[3]=band.second-band.first;upstream.setParams(p);
        std::vector<float> expected(16001),actual;
        for(int i=0;i<int(expected.size());++i)expected[i]=float(.9+.03*std::sin(i*.3)+.04*std::cos(i*.03));
        actual=expected;float *data=expected.data();upstream.process(int(expected.size()),&data);
        for(float &x:actual)x=wrapped.process(x);
        requireFilter(actual==expected,"OE float stream differs from upstream block output");
        // Exact upstream parameter change, preserving states for a continuous stream.
        wrapped.parameters(fs,400,4000);p[2]=2200;p[3]=3600;upstream.setParams(p);
        expected.assign(500,.5f);actual=expected;data=expected.data();upstream.process(int(expected.size()),&data);
        for(float &x:actual)x=wrapped.process(x);
        requireFilter(actual==expected,"OE parameter transition differs");
    }
    using namespace overlay;
    Cutoffs cfg{Pass::OpenEphys,5000,300,1800};
    FirHistory fir;History raw;
    QByteArray b(512*kFrameBytes,0);StreamBlockInfo info;
    for(int f=0;f<512;++f){info.frameIndices.append(f+3);for(int c=0;c<256;++c)
        qToLittleEndian<quint32>(500+300*((f+3)%4)+c,b.data()+f*kFrameBytes+c*4);}
    raw=decode(b,info,fir);SlotPreview worker(int(Pass::OpenEphys),cfg);auto lanes=worker.update(raw);
    for(int s=0;s<4;++s){
        OpenEphysBandpass expected(5000,300,1800);
        for(auto &ch:lanes[s])for(const auto &row:ch->samples[0])
            requireFilter(row[207]==expected.process(float(500+300*s+207)),"OE TDM does not equal per-slot upstream");
    }
    SpikeProcConfig detection;detection.sampleRate=20000;detection.notchHz=0;
    detection.highpassHz=300;detection.spikeLowpassHz=6000;detection.openEphysBandpass=true;
    detection.absoluteThreshold=true;detection.absThresholdV=-.01;
    SpikeProcessor detector;detector.configure(1,detection);
    QVector<double> pulse(6000,.9),disp;QVector<bool> flags;
    for(int i=5000;i<5010;++i)pulse[i]=.8;
    detector.processChannel(0,pulse,disp,flags);
    int total=0;for(int i=0;i<flags.size();++i)if(flags[i]){
        requireFilter(i>=5000,"OE startup transient treated as a spike");++total;
    }
    requireFilter(total>0,"OE detector did not recover after warmup");
    std::cout<<"PASS exact OE float output, parameter update, independent TDM slots\n";
}
static void pageBoundaries(){
    QTemporaryDir d;ConfigManager cfg(d.filePath("sweep.ini"));NetworkState net("127.0.0.1",1,1);SessionHub hub;
    SweepPlotPanel sweep(&cfg,&net);sweep.setSessionHub(&hub);
    sweep.m_hpSpin->setValue(300);sweep.m_spikeLpSpin->setValue(6000);
    sweep.setDisplayChannels({0});sweep.applyTdmState(true,true);sweep.applyProcConfig();
    requireFilter(sweep.m_fsSpin->isReadOnly(),"source rate is editable");
    requireFilter(sweep.m_proc.config().sampleRate==5000,"TDM rate not from hub");
    requireFilter(sweep.m_spikeLpSpin->value()==2250 && sweep.m_proc.config().spikeLowpassHz==2250,"actual LP not displayed");
    sweep.m_fsSpin->setValue(40000);sweep.applyProcConfig();
    requireFilter(sweep.m_proc.config().sampleRate==5000 && sweep.m_fsSpin->value()==20000,"rate editor overrides source");
    SpikePanel retained(&cfg);retained.setSessionHub(&hub);retained.applyTdmState(true,true);
    requireFilter(retained.currentConfig().proc.spikeLowpassHz==2250 && retained.m_lowpassValue->text().contains("2250"),"retention LP hidden or wrong");
    const auto screenshots=qEnvironmentVariable("FILTER_FIX_SCREENSHOTS");
    if(!screenshots.isEmpty()){
        ThemeManager theme;theme.apply("dark");const auto colors=theme.currentPalette();
        QMap<QString,QString> palette{{"plotBg",colors.plotBg.name()},{"axis",colors.plotAxis.name()},
            {"grid",colors.plotGrid.name()},{"border",colors.cardBorder.name()},{"wave",colors.plotWave.name()}};
        auto capture=[&](QWidget &page,const QString &name){
            page.resize(1180,1000);page.show();QApplication::processEvents();
            QPixmap picture(page.size());picture.fill(colors.appBg);
            QPainter p(&picture);page.render(&p);p.end();
            requireFilter(picture.save(QDir(screenshots).filePath(name)),"save filter screenshot");
        };
        sweep.setWaveTheme(palette);sweep.m_filterDesign->setCurrentIndex(1);capture(sweep,"sweep-oe.png");
        retained.setWaveTheme(palette);retained.m_filterDesign->setCurrentIndex(1);capture(retained,"retention-oe.png");
        sweep.m_filterDesign->setCurrentIndex(0);retained.hide();
    }
    sweep.applyTdmState(false,true);sweep.m_notchCombo->setCurrentIndex(sweep.m_notchCombo->findData(0));
    sweep.m_spikeLpSpin->setValue(6000);sweep.setDisplayChannels({0});sweep.resize(1100,700);sweep.show();QApplication::processEvents();
    sweep.m_streaming=true;
    auto feed=[&](qint64 first,double v,bool boundary){
        {QMutexLocker l(&sweep.m_streamState->lock);auto &q=sweep.m_streamState->buffers[0];q.clear();
         for(int i=0;i<300;++i)q.enqueue(v);sweep.m_streamState->totalSamples[0]=first+300;
         if(boundary)++sweep.m_streamState->signalRevision;}
        sweep.refresh();double peak=0;
        const auto n=sweep.m_view->m_totalSamples;
        for(auto i=qMax(qint64(0),n-300);i<n;++i)peak=std::max(peak,std::abs(double(sweep.m_view->m_samples[0][i%sweep.m_view->m_sampleCapacity])));
        return peak;
    };
    feed(0,.9,false);
    requireFilter(feed(20000,.7,false)<1e-7,"known gap created filter transient");
    requireFilter(feed(20300,.2,true)<1e-7,"reference boundary created filter transient");
    sweep.m_streaming=false;
    QFile fixture(d.filePath("fractional.bin"));
    requireFilter(fixture.open(QIODevice::WriteOnly) && fixture.write(QByteArray(64*kFrameBytes,0))==64*kFrameBytes,"fractional source fixture");
    fixture.close();
    const double frameRate=74404.7619047619;
    requireFilter(hub.startReplay(fixture.fileName(),frameRate),"fractional replay source");
    sweep.applyTdmState(true,true);sweep.applyProcConfig();
    requireFilter(std::abs(sweep.m_proc.config().sampleRate-frameRate/4)<1e-9,"filter rate rounded or taken from UI instead of source");
    hub.stop();sweep.shutdown();retained.shutdown();
    std::cout<<"PASS source Fs, actual LP labels, sweep gap and reference boundaries\n";
}
static void referenceWorker(bool oe){
    auto q=std::make_shared<ThreadSafeQueue<QByteArray>>(16);
    SpikeSnippetStore store;requireFilter(store.configure(256,33,8),"store allocation");
    std::atomic_bool stop{false};std::atomic<int> ref{0},processed{0};
    SpikeDetectConfig cfg;cfg.proc.sampleRate=20000;cfg.proc.notchHz=0;cfg.proc.highpassHz=300;
    cfg.proc.spikeLowpassHz=6000;cfg.proc.absoluteThreshold=true;cfg.proc.absThresholdV=-.01;cfg.proc.openEphysBandpass=oe;
    SpikeDetectWorker worker(q,&store,&stop,cfg,nullptr,&ref);
    QObject::connect(&worker,&SpikeDetectWorker::framesProcessed,[&](qint64 n){processed+=int(n);});
    worker.start();
    bool ok=true;
    int block=0;
    for(int mode:{0,1,2,0,0}){
        QThread::msleep(230);ref=mode;
        const int first=processed.load(),n=6000;
        QByteArray bytes(n*kFrameBytes,Qt::Uninitialized);StreamBlockInfo info;
        const int sourceFirst=first+(block==4?20000:0);
        for(int f=0;f<n;++f){info.frameIndices.append(sourceFirst+f);
            for(int c=0;c<256;++c)qToLittleEndian<quint32>((quint32(sourceFirst+f)<<12)|(block==4?1000u:2048u),bytes.data()+f*kFrameBytes+c*4);}
        q->push(bytes,false,nullptr,info);
        ok=ok&&waitFilter([&](){return processed.load()>=first+n;});
        for(int c=0;c<256;++c)ok=ok&&store.totalSpikes(c)==0;
        ++block;
    }
    stop=true;q->wakeAll();worker.wait();
    requireFilter(ok,"switching reference creates retained spike");
    std::cout<<"PASS reference Off/CAR/Median/Off and gap, OE="<<oe<<", zero false spikes\n";
}
static void sorterBoundaries(){
    auto queue=std::make_shared<ThreadSafeQueue<QByteArray>>(8);
    auto state=std::make_shared<RealtimeStreamState>();state->channels={0};state->maxSamples=4096;
    std::atomic_bool stop{false};std::atomic<int> ref{0};
    DataSorter sorter(queue,state,&stop,nullptr,&ref);sorter.start();
    auto send=[&](int first){
        QByteArray bytes(128*kFrameBytes,Qt::Uninitialized);StreamBlockInfo info;
        for(int i=0;i<128;++i){info.frameIndices.append(first+i);
            for(int c=0;c<256;++c)qToLittleEndian<quint32>((quint32(first+i)<<12)|2048u,bytes.data()+i*kFrameBytes+c*4);}
        queue->push(bytes,false,nullptr,info);
        return waitFilter([&](){QMutexLocker l(&state->lock);return state->totalSamples.value(0)==first+128;});
    };
    bool ok=send(0);ref=1;ok=ok&&send(128);quint64 revision=0;
    {QMutexLocker l(&state->lock);revision=state->signalRevision;
     std::cout<<"sorter ref revision="<<revision<<" samples="<<state->buffers[0].size()
              <<" value="<<state->buffers[0].value(0)<<'\n';
     ok=ok&&revision>0 && state->buffers[0].size()==128 && std::abs(state->buffers[0].first())<1e-12;}
    ok=ok&&send(1000);
    {QMutexLocker l(&state->lock);ok=ok&&state->signalRevision>revision && state->buffers[0].isEmpty();}
    ok=ok&&send(1128);
    stop=true;queue->wakeAll();sorter.wait();
    requireFilter(ok,"sorter did not publish gap/reference boundary atomically with buffered data");
    std::cout<<"PASS production sorter reference/gap revision and buffer separation\n";
}
bool filterBoundaryCases(){
    try{equivalent();pageBoundaries();sorterBoundaries();referenceWorker(false);referenceWorker(true);return true;}
    catch(const std::exception &e){std::cerr<<"FAIL filter boundaries: "<<e.what()<<'\n';return false;}
}
