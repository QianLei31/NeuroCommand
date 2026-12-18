#include "signal/array_spectrum.h"
#include "signal/sndr_calculator.h"
#include "core/channel_routing.h"
#include "core/constants.h"
#include <QtEndian>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace ccv2 {
void SpectrumHistory::clear() { blocks.clear();frames=0;next=-1;++revision; }

void SpectrumHistory::append(const QByteArray &bytes,const StreamBlockInfo &info,qint64 dropped,int capacity) {
    const int n=info.frameIndices.size();
    if(n<=0 || bytes.size()!=qint64(n)*kFrameBytes || capacity<=0){clear();return;}
    int start=0;
    for(int i=1;i<n;++i)if(info.frameIndices[i]!=info.frameIndices[i-1]+1) start=i;
    if(start || dropped || info.recordedGapBefore || (next>=0 && next!=info.firstFrame()))clear();
    next=info.nextFrame();
    start=qMax(start,n-capacity);
    blocks.push_back({bytes,start,n-start});frames+=n-start;
    trim(capacity);
}
void SpectrumHistory::trim(int capacity) {
    while(frames>capacity){
        auto &b=blocks.front();
        const int take=qMin(b.frames,frames-capacity);
        b.offset+=take;b.frames-=take;frames-=take;
        if(!b.frames)blocks.pop_front();
    }
}

ArraySpectrum computeArraySpectrum(const SpectrumHistory &history,int n,int avg,bool tdm,double frameRate,
                                   const std::atomic_bool &cancel) {
    const int phases=tdm?kTdmPhaseCount:1;
    if(n<kArrayMinFft || n>kArrayMaxFft || (n&(n-1)) || avg<1 || avg>8 || avg*n>kArrayMaxLaneSamples ||
       !std::isfinite(frameRate) || frameRate<=0 || history.frames!=n*avg*phases)return {};
    ArraySpectrum out;out.points=n;out.rows=kChannelsTotal*phases;out.averages=avg;
    out.fs=frameRate/phases;out.end=history.next;out.first=out.end-history.frames;
    const int bins=out.bins();
    out.db.resize(out.rows*bins);
    std::array<int,321> histogram{};int population=0;double highest=-300;
    constexpr int tile=8;
    for(int adc=0;adc<kChannelsTotal;adc+=tile){
        QVector<QVector<double>> volts(tile*phases,QVector<double>(n));
        QVector<QVector<double>> power(tile*phases,QVector<double>(bins,0.));
        int f=0;
        for(const auto &block:history.blocks){
            const auto *base=reinterpret_cast<const uchar*>(block.bytes.constData())+qsizetype(block.offset)*kFrameBytes;
            for(int j=0;j<block.frames;++j,++f){
                const auto *src=base+qsizetype(j)*kFrameBytes+adc*4;
                const int slot=tdm?tdmPhaseForFrame(out.first+f):0;
                const int i=(f/phases)%n;
                for(int a=0;a<tile;++a)
                    volts[a*phases+slot][i]=(qFromLittleEndian<quint32>(src+4*a)&kAdcSampleMask)*kAdcVoltsPerCode;
                if((f+1)%(n*phases))continue;
                for(int lane=0;lane<tile*phases;++lane){
                    if(cancel.load())return {};
                    const auto psd=noisePowerSpectrum(volts[lane],out.fs);
                    for(int k=0;k<bins;++k)power[lane][k]+=psd[k];
                }
            }
        }
        for(int lane=0;lane<tile*phases;++lane)for(int k=0;k<bins;++k){
            const double p=power[lane][k]/avg;
            const double db=p>0?10*std::log10(p):-std::numeric_limits<double>::infinity();
            out.db[(adc*phases+lane)*bins+k]=float(db);
            out.peakDb=qMax(out.peakDb,db);
            if(k && std::isfinite(db)){
                ++histogram[qBound(0,int(std::floor(db))+300,320)];++population;highest=qMax(highest,db);
            }
        }
    }
    if(population){
        int k=0,c=0;
        for(;k<320;++k)if((c+=histogram[k])>=qMax(1,population/100))break;
        out.high=std::ceil(highest/10)*10;
        out.low=qMin(out.high-20.,std::floor((k-300)/10.)*10);
    }
    return out;
}
}
