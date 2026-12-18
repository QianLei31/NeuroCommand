#pragma once
#include "core/constants.h"
#include "core/stream_block_info.h"
#include <QByteArray>
#include <QtEndian>
#include <array>
#include <deque>
#include <memory>
#include <limits>
#include <vector>

namespace ccv2::overlay {
using Codes = std::array<quint16, kChannelsTotal>;
inline constexpr int divisor[]{1,4,16};
// Integer FIR sums retain fractional codes exactly. Seed the delay line
// with the first delivered sample at each epoch or source discontinuity.
struct FirHistory {
    std::array<Codes,16> delay{};
    Codes sum4{},sum16{};
    int pos=0;
    qint64 next=-1;
    quint64 epoch=0;
    void advance(qint64 frame,const Codes &v,Codes &four,Codes &sixteen) {
        if(frame!=next){
            delay.fill(v);pos=0;
            for(int c=0;c<kChannelsTotal;++c){sum4[c]=4*v[c];sum16[c]=16*v[c];}
        }
        const auto &old4=delay[(pos+12)%16];
        for(int c=0;c<kChannelsTotal;++c){
            four[c]=sum4[c]=sum4[c]+v[c]-old4[c];
            sixteen[c]=sum16[c]=sum16[c]+v[c]-delay[pos][c];
        }
        delay[pos]=v;pos=(pos+1)%16;next=frame+1;
    }
};
template<class T> struct Extrema {
    std::array<T,kChannelsTotal> low,high;
    Extrema(){low.fill(std::numeric_limits<T>::max());high.fill(std::numeric_limits<T>::lowest());}
    template<class Row> void addFrame(const Row &row) {
        for (int ch=0; ch<kChannelsTotal; ++ch) {
            const T v=row[ch];
            low[ch]=std::min(low[ch],v);
            high[ch]=std::max(high[ch],v);
        }
    }
    template<class U> void merge(const Extrema<U> &r) {
        for (int ch=0; ch<kChannelsTotal; ++ch) {
            low[ch]=std::min(low[ch],T(r.low[ch]));
            high[ch]=std::max(high[ch],T(r.high[ch]));
        }
    }
};

using Range=Extrema<quint16>;
// Immutable contiguous source interval; extrema align to absolute frame bins.
struct Chunk {
    static constexpr int group=32;
    qint64 first,end;
    std::array<std::vector<Codes>,3> samples;
    std::array<std::vector<Range>,3> groups;
    Chunk(const char *bytes,qsizetype n,qint64 origin,FirHistory &fir)
        :first(origin),end(origin+n) {
        for(int k=0;k<3;++k){
            samples[k].resize(size_t(n)); groups[k].resize(size_t((end-1)/group-first/group+1));
        }
        for(qsizetype i=0;i<n;++i){
            auto &raw=samples[0][i];
            for(int c=0;c<kChannelsTotal;++c)
                raw[c]=qFromLittleEndian<quint32>(bytes+i*kFrameBytes+4*c)&kAdcSampleMask;
            fir.advance(first+i,raw,samples[1][i],samples[2][i]);
            for(int k=0;k<3;++k)groups[k][(first+i)/group-first/group].addFrame(samples[k][i]);
        }
    }
};
using History=std::deque<std::shared_ptr<const Chunk>>;
inline History decode(const QByteArray &data,const StreamBlockInfo &info,FirHistory &fir) {
    if(fir.epoch!=info.epoch){fir.next=-1;fir.epoch=info.epoch;}
    History parts;
    if (!info.valid() || data.size()!=info.frameIndices.size()*kFrameBytes) return parts;
    for(qsizetype i=0,n=info.frameIndices.size();i<n;) {
        qsizetype j=i+1;
        while(j<n && info.frameIndices[j]==info.frameIndices[j-1]+1) ++j;
        parts.push_back(std::make_shared<Chunk>(data.constData()+i*kFrameBytes,j-i,info.frameIndices[i],fir));
        i=j;
    }
    return parts;
}

struct Bin : Extrema<float> {qint64 first=0,last=-1;};
template<class Chunks> inline std::vector<Bin> bins(const Chunks &history,qint64 start,qint64 end,int pixels,int filter=0) {
    int stride=1;
    while(qint64(stride)*qMax(1,pixels)<end-start) stride*=2;
    std::vector<Bin> out;
    out.reserve(qMax(1,pixels)+2);
    for(const auto &c:history) {
        const auto stop=std::min(end,c->end);
        for(auto f=std::max(start,c->first);f<stop;) {
            if(out.empty() || out.back().last+1!=f || out.back().first/stride!=f/stride) {
                out.emplace_back();
                out.back().first=f;
            }
            auto &b=out.back();
            const auto limit=std::min(stop,(f/stride+1)*stride);
            while(f<limit) {
                const auto groupEnd=std::min(c->end,(f/Chunk::group+1)*Chunk::group);
                if((f==c->first || f%Chunk::group==0) && groupEnd<=limit) {
                    b.merge(c->groups[filter][size_t(f/Chunk::group-c->first/Chunk::group)]);
                    f=groupEnd;
                } else {
                    b.addFrame(c->samples[filter][size_t(f++-c->first)]);
                }
            }
            b.last=f-1;
        }
    }
    return out;
}
}
