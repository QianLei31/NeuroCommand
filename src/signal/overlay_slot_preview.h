#pragma once
#include "signal/overlay_hz_preview.h"
#include "core/channel_routing.h"

namespace ccv2::overlay {
using Lanes=std::array<HzHistory,kTdmPhaseCount>;

// Chunks use per-slot sample indices internally; source time is 4*i+slot.
// Each slot owns its FIR and IIR delay lines, never the interleaved stream's.
class SlotPreview {
public:
    SlotPreview(int mode,Cutoffs cfg):mode(mode),cfg(cfg),oe{OeSectionBank(cfg),OeSectionBank(cfg),OeSectionBank(cfg),OeSectionBank(cfg)} {
        if(mode<3)return;
        Q_ASSERT(cfg.valid());
        for(int s=0;s<4;++s){
            if(cfg.hp())hp[s].coeff=Biquad::highpass(cfg.low,cfg.fs);
            if(cfg.lp())lp[s].coeff=Biquad::lowpass(cfg.high,cfg.fs);
        }
    }
    Lanes update(const History &raw){
        if(raw.empty())return {};
        if(last==raw.back())return lanes;
        auto it=last?std::find(raw.begin(),raw.end(),last):raw.end();
        if(it==raw.end()){lanes={};next=-1;it=raw.begin();}else ++it;
        for(int s=0;s<4;++s)while(!lanes[s].empty() && 4*(lanes[s].front()->end-1)+s<raw.front()->first)lanes[s].pop_front();
        for(;it!=raw.end();++it){
            const auto &src=**it;
            const bool reset=src.first!=next;
            if(reset){for(auto &f:fir)f.next=-1;seed.fill(true);}
            for(int s=0;s<4;++s){
                const auto f0=src.first+((s-tdmPhaseForFrame(src.first)+4)%4);
                if(f0>=src.end)continue;
                auto dst=std::make_shared<HzChunk>();
                dst->first=f0/4;dst->end=(src.end-1-f0)/4+1+dst->first;
                auto &rows=dst->samples[0];rows.resize(dst->end-dst->first);
                auto &groups=dst->groups[0];groups.resize((dst->end-1)/Chunk::group-dst->first/Chunk::group+1);
                for(qint64 f=f0;f<src.end;f+=4){
                    const auto &input=src.samples[0][f-src.first];auto &row=rows[(f-f0)/4];
                    if(mode==1 || mode==2){
                        Codes four,sixteen;fir[s].advance(f/4,input,four,sixteen);
                        const auto &sum=mode==1?four:sixteen;
                        for(int c=0;c<256;++c)row[c]=float(sum[c])/divisor[mode];
                    }else{
                        for(int c=0;c<256;++c){
                            double v=input[c];
                            if(mode==int(Pass::OpenEphys))v=oe[s].step(c,float(v),seed[s]);
                            else{
                                if(mode>=3 && cfg.hp())v=hp[s].step(c,v,seed[s],true);
                                if(mode>=3 && cfg.lp())v=lp[s].step(c,v,seed[s],false);
                            }
                            row[c]=float(v);
                        }
                    }
                    seed[s]=false;groups[(f/4)/Chunk::group-dst->first/Chunk::group].addFrame(row);
                }
                lanes[s].push_back(std::move(dst));
            }
            next=src.end;
        }
        last=raw.back();return lanes;
    }
private:
    int mode;
    Cutoffs cfg;
    std::array<FirHistory,4> fir;
    std::array<SectionBank,4> hp,lp;
    std::array<OeSectionBank,4> oe;
    std::array<bool,4> seed{};
    qint64 next=-1;
    std::shared_ptr<const Chunk> last;
    Lanes lanes;
};
}
