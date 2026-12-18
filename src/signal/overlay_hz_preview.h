#pragma once
#include "signal/raw_overlay_history.h"
#include "signal/spike_filter.h"
#include <cmath>

namespace ccv2::overlay {
enum class Pass { Low=3, High, Band, OpenEphys };
struct Cutoffs {
    Pass pass;
    double fs,low,high;
    bool hp() const {return pass!=Pass::Low;}
    bool lp() const {return pass!=Pass::High;}
    bool valid() const {
        // Match the coefficient factories' supported frequency interval.
        const auto supported=[this](double f){return f>=0.1 && f<=0.49*fs;};
        return std::isfinite(fs) && fs>=1 && (!hp() || supported(low))
            && (!lp() || supported(high)) && ((pass!=Pass::Band && pass!=Pass::OpenEphys) || low<high);
    }
};

using FloatRow=std::array<float,kChannelsTotal>;
struct HzChunk {
    qint64 first,end;
    std::array<std::vector<FloatRow>,1> samples;
    std::array<std::vector<Extrema<float>>,1> groups;
};
using HzHistory=std::deque<std::shared_ptr<const HzChunk>>;

// One coefficient set, independent double-precision delay state for each ADC.
struct SectionBank {
    Biquad coeff;
    std::array<double,kChannelsTotal> z1{},z2{};
    double step(int c,double x,bool seed,bool highpass){
        if(seed){
            const double dc=highpass?0.:x;
            z1[c]=dc-coeff.b0*x;
            z2[c]=coeff.b2*x-coeff.a2*dc;
        }
        const double y=coeff.b0*x+z1[c];
        z1[c]=coeff.b1*x-coeff.a1*y+z2[c];
        z2[c]=coeff.b2*x-coeff.a2*y;
        return y;
    }
};

struct OeSectionBank {
    std::array<std::unique_ptr<OpenEphysBandpass>,kChannelsTotal> filters;
    Cutoffs spec;
    explicit OeSectionBank(Cutoffs cfg):spec(cfg){}
    float step(int c,float v,bool reset){
        if(!filters[c] || reset)filters[c]=std::make_unique<OpenEphysBandpass>(spec.fs,spec.low,spec.high);
        return filters[c]->process(v);
    }
};
// Owned by one serial display job. Overlapping snapshots reuse samples and
// delay state; a new setting or timeline gets a new cache.
class HzPreview {
public:
    explicit HzPreview(Cutoffs cfg):spec(cfg),oe(cfg) {
        Q_ASSERT(spec.valid());
        if(spec.hp())hp.coeff=Biquad::highpass(spec.low,spec.fs);
        if(spec.lp())lp.coeff=Biquad::lowpass(spec.high,spec.fs);
    }
    HzHistory update(const History &raw){
        if(raw.empty())return {};
        if(last==raw.back())return chunks;
        auto it=last?std::find(raw.begin(),raw.end(),last):raw.end();
        if(it==raw.end()){chunks.clear();next=-1;it=raw.begin();}
        else ++it;
        while(!chunks.empty() && chunks.front()->end<=raw.front()->first)chunks.pop_front();
        for(;it!=raw.end();++it){
            const auto &src=**it;
            auto dst=std::make_shared<HzChunk>();dst->first=src.first;dst->end=src.end;
            auto &rows=dst->samples[0];rows.resize(src.samples[0].size());
            auto &groups=dst->groups[0];groups.resize(src.groups[0].size());
            for(size_t i=0;i<rows.size();++i){
                const qint64 f=src.first+qint64(i);const bool seed=f!=next;
                for(int ch=0;ch<kChannelsTotal;++ch){
                    double v=src.samples[0][i][ch];
                    if(spec.pass==Pass::OpenEphys)v=oe.step(ch,float(v),seed);
                    else{
                        if(spec.hp())v=hp.step(ch,v,seed,true);
                        if(spec.lp())v=lp.step(ch,v,seed,false);
                    }
                    rows[i][ch]=float(v);
                }
                groups[f/Chunk::group-src.first/Chunk::group].addFrame(rows[i]);
                next=f+1;
            }
            chunks.push_back(std::move(dst));
        }
        last=raw.back();return chunks;
    }
private:
    Cutoffs spec;
    SectionBank hp,lp;
    OeSectionBank oe;
    std::shared_ptr<const Chunk> last;
    HzHistory chunks;
    qint64 next=-1;
};
}
