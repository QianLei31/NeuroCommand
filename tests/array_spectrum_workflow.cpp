#include <QtWidgets>
#include <QtEndian>
#include <cmath>
#include <complex>
#include <stdexcept>
#include <iostream>
#include "core/constants.h"
#include "io/session_recorder.h"
#include "service/session_hub.h"
#include "ui/command_center_main_window.h"
#include "ui/array_spectrum_panel.h"

namespace ccv2 {
namespace {
constexpr double tau=6.2831853071795864769;
constexpr int nfft=2048;
constexpr int slotBin[]={13,25,49,85};
void check(bool ok,const char *s){if(!ok)throw std::runtime_error(s);}
template<class F> void waitFor(F f,const char *s){
    QElapsedTimer t;t.start();
    while(!f() && t.elapsed()<8000){QApplication::processEvents();QThread::msleep(3);}
    check(f(),s);
}
int code(int adc,int slot,int k){
    unsigned h=quint32(k)*2654435761u+quint32(adc*4+slot+1)*2246822519u;
    h^=h>>15;h*=3266489917u;h^=h>>16;
    double v=2048+((int(h&255)-128)/128.)*(3+adc/32)+9*std::sin(tau*4*k/nfft);
    if(adc==7)v+=(80+slot*25)*std::sin(tau*slotBin[slot]*k/nfft);
    if(adc==255)v+=220*std::sin(tau*(220+20*slot)*k/nfft);
    return qRound(v);
}
QString fixture(const QString &dir,bool tdm) {
    const int phases=tdm?4:1,origin=tdm?5:0;
    SessionMetadata meta;meta.frameOrigin=origin;meta.tdmKnown=true;meta.tdmEnabled=tdm;meta.sampleRate=8192*phases;
    QByteArray data(2*nfft*phases*kFrameBytes,Qt::Uninitialized);
    for(int f=0;f<2*nfft*phases;++f){
        const int t=origin+f;
        for(int a=0;a<256;++a)qToLittleEndian<quint32>((quint32(t)<<12)|code(a,t%phases,t/phases),
            data.data()+qsizetype(f)*kFrameBytes+4*a);
    }
    SessionRecorder w;auto path=w.start(dir,tdm?"array_tdm":"array_direct",0,meta);
    check(!path.isEmpty() && w.write(data) && w.stop(),"array fixture");
    return path;
}
// Direct complex DFT of two independent Hann-windowed segments, including
// the nonzero origin and each slot's actual first sample.
double referenceDb(int adc,int slot,int phases,int bin){
    const int origin=phases==4?5:0, offset=(slot-origin%phases+phases)%phases;
    double p=0;
    for(int segment=0;segment<2;++segment){
        int start=(origin+offset)/phases+segment*nfft;
        double mean=0,energy=0;std::complex<double> sum{};
        for(int n=0;n<nfft;++n)mean+=code(adc,slot,start+n)*kAdcVoltsPerCode/nfft;
        for(int n=0;n<nfft;++n){
            const double win=.5-.5*std::cos(tau*n/(nfft-1));
            sum+=(code(adc,slot,start+n)*kAdcVoltsPerCode-mean)*win*std::polar(1.,-tau*n*bin/nfft);
            energy+=win*win;
        }
        p+=std::norm(sum)*(bin==0 || bin==nfft/2?1:2)/(8192*energy*2);
    }
    return 10*std::log10(p);
}
void screenshot(QWidget &w,const QString &name){
    const QString dir=qEnvironmentVariable("NL_ARRAY_SPECTRUM_SHOTS");
    if(!dir.isEmpty())check(w.grab().save(QDir(dir).filePath(name+".png")),"save spectrum screenshot");
}
}
class ArraySpectrumTest {
public:
    static void run(CommandCenterMainWindow &w,const QString &dir){
        SpectrumHistory h;
        StreamBlockInfo info;info.frameIndices={10,11,13,14};
        h.append(QByteArray(4*kFrameBytes,0),info,0,16);
        check(h.frames==2 && h.next==15,"within-block gap discards earlier samples");
        info.frameIndices={15,16};info.recordedGapBefore=1;
        h.append(QByteArray(2*kFrameBytes,0),info,0,16);
        check(h.frames==2,"declared recording gap is never padded");
        info.recordedGapBefore=0;info.frameIndices={18,19};
        h.append(QByteArray(2*kFrameBytes,0),info,kFrameBytes,16);
        check(h.frames==2 && h.revision>=3,"display drops restart the window");

        auto *view=static_cast<ArraySpectrumPanel*>(w.findChild<QWidget*>("arraySpectrumWorkspace"));
        auto *tabs=w.findChild<QTabBar*>("analyzerViews");
        auto *hub=w.findChild<SessionHub*>();
        check(view&&tabs&&hub,"array workspace controls");
        for(auto *b:w.findChildren<QPushButton*>())if(b->text()==QStringLiteral("分析器"))b->click();
        tabs->setCurrentIndex(1);QApplication::processEvents();
        auto *canvas=view->findChild<QWidget*>("arraySpectrumPlot");
        check(canvas && canvas->isHidden() && view->m_modes->currentIndex()==0 && !view->m_adcSpin->isEnabled(),
              "idle workspace has no empty plot; overlay is the default");
        screenshot(w,"idle");
        check(view->m_fft->itemData(0).toInt()==2048 && view->m_fft->currentData().toInt()==2048,
              "array FFT minimum and default are 2048 per lane");
        view->m_fft->setCurrentIndex(view->m_fft->findData(16384));
        check(view->m_average->findData(4)==-1 && view->m_average->currentData().toInt()==2,"long FFT keeps bounded history");
        view->m_fft->setCurrentIndex(view->m_fft->findData(nfft));
        view->m_average->setCurrentIndex(view->m_average->findData(2));
        for(bool tdm:{false,true}){
            const int phases=tdm?4:1;
            check(hub->startReplay(fixture(dir,tdm),1000),"start spectrum replay");
            check(!view->m_frame && view->m_queue && view->m_tdm==tdm,"new source has no stale spectrum");
            hub->replayTogglePlay();
            waitFor([&]{return bool(view->m_frame);},"frequency snapshot available");
            auto frame=view->m_frame;
            check(frame->rows==256*phases && frame->fs==8192 && frame->points==nfft &&
                  frame->first==(tdm?5:0) && frame->end-frame->first==2*nfft*phases,"synchronized frame interval");
            for(int adc=0;adc<256;++adc)for(int s=0;s<phases;++s){
                const int bin=adc==7?slotBin[s]:4;
                check(std::abs(frame->at(adc*phases+s,bin)-referenceDb(adc,s,phases,bin))<.0001,
                      "every row matches independent one-sided PSD and slot ordering");
            }
            for(int bin:{0,1,nfft/2})
                check(std::abs(frame->at(7*phases,bin)-referenceDb(7,0,phases,bin))<.0001,"edge-bin normalization");
            view->m_modes->setCurrentIndex(1);view->m_adcSpin->setValue(7);
            QApplication::processEvents();
            const auto r=canvas->rect().adjusted(62,20,-14,-27);
            const int s=tdm?2:0;
            const int x=qRound(std::log(double(slotBin[s]))/std::log(double(nfft/2))*(r.width()-1));
            QPointF pos=r.topLeft()+QPoint(x,r.height()/2);
            check(view->m_adcSpin->isEnabled() && view->m_adc==7 && view->m_frame==frame,"ADC comparison reuses snapshot");
            const double adcDb=referenceDb(7,s,phases,slotBin[s]);
            for(int unit=0;unit<3;++unit)for(int side=0;side<2;++side){
                view->m_units->setCurrentIndex(unit);view->m_reference->setCurrentIndex(side);
                const double gain=side?view->m_gain->value():1.;
                const double reading=unit==0?adcDb+10*std::log10((1.5*8192/(nfft-1))/(1.8*1.8/8)):
                    unit==1?adcDb-20*std::log10(gain):std::pow(10.,adcDb/20.)*1e9/gain;
                QHelpEvent help(QEvent::ToolTip,pos.toPoint(),canvas->mapToGlobal(pos.toPoint()));
                QApplication::sendEvent(canvas,&help);
                const QString tip=QToolTip::text();
                check(tip.contains(QString::number(reading,'g',5)) && view->m_frame==frame,
                      "ADC tooltip follows units and side on the same samples");
                QToolTip::hideText();
            }
            view->m_units->setCurrentIndex(1);view->m_reference->setCurrentIndex(0);
            screenshot(w,tdm?"tdm-adc":"direct-adc");
            view->m_hold->setChecked(true);
            view->m_modes->setCurrentIndex(0);view->m_units->setCurrentIndex(2);view->m_reference->setCurrentIndex(1);view->m_gain->setValue(60);
            check(view->m_frame==frame && !view->m_adcSpin->isEnabled(),"overlay uses entire same matrix");
            screenshot(w,tdm?"tdm-overlay":"direct-overlay");
            check(view->m_axisType->currentIndex()==0,"noise density defaults to logarithmic scale");
            const QRect interior=canvas->rect().adjusted(65,22,-18,-30);
            auto logPixels=canvas->grab().toImage().copy(interior);
            view->m_axisType->setCurrentIndex(1);
            check(view->m_frame==frame && canvas->grab().toImage().copy(interior)!=logPixels,
                  "linear/log toggle rerenders the overlay geometry, not just the labels");
            screenshot(w,tdm?"tdm-linear-nv":"direct-linear-nv");
            view->m_axisType->setCurrentIndex(0);
            // Removing one non-selected row with a unique tone must change the
            // overlay raster even though the four selected spectra are identical.
            auto before=canvas->grab().toImage();
            auto masked=std::make_shared<ArraySpectrum>(*frame);
            std::fill(masked->db.end()-masked->bins(),masked->db.end(),-std::numeric_limits<float>::infinity());
            view->m_frame=masked;view->repaintSpectrum();
            check(canvas->grab().toImage()!=before,"last non-selected row participates in full overlay");
            view->m_frame=frame;view->repaintSpectrum();
            view->m_hold->setChecked(false);view->m_units->setCurrentIndex(0);
            if(tdm){
                view->m_modes->setCurrentIndex(1);w.resize(1280,720);QApplication::processEvents();
                screenshot(w,"tdm-adc-small");
                view->m_fft->setCurrentIndex(view->m_fft->findData(16384));
                check(!view->m_frame,"insufficient samples must not display the previous window");
                view->m_fft->setCurrentIndex(view->m_fft->findData(nfft));
                waitFor([&]{return bool(view->m_frame);},"paused data can be reanalysed at supported FFT length");
            }
            hub->stop();check(!view->m_queue && !view->m_frame,"stopped source detaches and clears");
        }
        tabs->setCurrentIndex(0);check(!view->m_queue,"no hidden subscriber");
        std::cout<<"PASS: 256 and 1024 spectra, Hann linear PSD averages, edge bins, gaps, slot selection and full overlay\n";
    }
};
}
void arraySpectrumWorkflow(ccv2::CommandCenterMainWindow &w,const QString &out){ccv2::ArraySpectrumTest::run(w,out);}
