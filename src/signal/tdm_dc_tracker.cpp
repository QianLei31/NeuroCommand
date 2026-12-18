#include "signal/tdm_dc_tracker.h"
#include <QtEndian>
#include <algorithm>
#include <cmath>

namespace ccv2 {
namespace {
using Four=std::array<double,4>;
double error(const Four &x,const Four &ref,int shift) {
    double sum=0; for(int p=0;p<4;++p){double d=x[p]-ref[(p-shift+4)%4];sum+=d*d;}return std::sqrt(sum/4);
}
double median(double *a,int n){std::sort(a,a+n);return (a[(n-1)/2]+a[n/2])*0.5;}
}
TdmDcTracker::TdmDcTracker(double fs):m_refreshFrames(qMax(15*256,int(std::round(fs*.5)))) {}
void TdmDcTracker::discontinuity(){
    m_sum={};m_frames=0;m_next=-1;m_windows.clear();m_ready=false;m_candidate=-1;
    m_streak=m_unknown=m_stableRun=m_localFrames=m_offset=0;m_priorLast=-1;
}
std::optional<TdmDcTracker::Result> TdmDcTracker::add(const char *frame,qint64 index){
    if(m_next>=0 && index!=m_next)discontinuity();
    if(!m_frames)m_first=index;
    m_next=index+1;
    auto &sum=m_sum[m_frames/64][index%4];
    for(int c=0;c<256;++c)sum[c]+=qFromLittleEndian<quint32>(frame+4*c)&4095;
    if(++m_frames<256)return {};
    Window w;w.first=m_first;w.last=index;
    for(int c=0;c<256;++c){
        double common=0;
        for(int p=0;p<4;++p){double means[4];for(int s=0;s<4;++s)means[s]=m_sum[s][p][c]/16.;
            w.dc[c][p]=median(means,4); common+=w.dc[c][p];}
        for(double &v:w.dc[c])v-=common/4; // One common offset, not four independent DC removals.
    }
    m_sum={};m_frames=0;m_windows.push_back(std::move(w));if(m_windows.size()>32)m_windows.pop_front();
    return classify();
}
TdmDcTracker::Anchor TdmDcTracker::anchor(int begin,int end) const{
    Anchor a;const int n=end-begin;
    for(int c=0;c<256;++c){
        for(int p=0;p<4;++p){double values[32];for(int i=0;i<n;++i)values[i]=m_windows[begin+i].dc[c][p];a.dc[c][p]=median(values,n);}
        auto &v=a.dc[c]; const auto mm=std::minmax_element(v.begin(),v.end());
        const double sep=std::min({error(v,v,1),error(v,v,2),error(v,v,3)});
        double jitter[32];for(int i=0;i<n;++i)jitter[i]=error(m_windows[begin+i].dc[c],v,0);
        a.sep[c]=sep;a.ok[c]=*mm.second-*mm.first>=8 && sep>=std::max(3.,5*median(jitter,n));
    }return a;
}
TdmDcTracker::Vote TdmDcTracker::vote(const Anchor &a,const Pattern &x,const Anchor *valid){
    int votes[4]{},banks[4][8]{},parity[4][2]{},pTotal[2]{};
    Vote v;
    for(int c=0;c<256;++c){
        if(!a.ok[c]||(valid&&!valid->ok[c]))continue;
        ++v.usable;Four e;for(int k=0;k<4;++k)e[k]=error(x[c],a.dc[c],k);
        const int k=int(std::min_element(e.begin(),e.end())-e.begin());std::sort(e.begin(),e.end());
        if(e[0]>.45*a.sep[c]||e[1]<1.6*std::max(.05,e[0]))continue;
        ++v.total;++votes[k];++banks[k][c/32];++parity[k][c%2];++pTotal[c%2];
    }
    const int k=int(std::max_element(votes,votes+4)-votes);
    v.yes=votes[k];for(int bank:banks[k])v.banks+=bank>=2;
    if(v.total>=std::max(8,int(std::ceil(.30*v.usable))) && v.yes>=.80*v.total && v.banks>=3 &&
        pTotal[0]>=3 && pTotal[1]>=3 && parity[k][0]>=.75*pTotal[0] && parity[k][1]>=.75*pTotal[1])v.shift=k;
    return v;
}
TdmDcTracker::Result TdmDcTracker::classify(){
    const int n=int(m_windows.size());const auto &w=m_windows.back();
    Result r;r.windowFirst=w.first;r.windowLast=w.last;r.segment=m_segment;
    auto evidence=[&](const Vote &v){r.usable=v.usable;r.voters=v.total;r.support=v.yes;r.banks=v.banks;};
    if(!m_ready){
        if(n<15)return r;
        // Train on eight windows, validate on seven disjoint later windows.
        const auto a=anchor(n-15,n-7), b=anchor(n-7,n);
        auto v=vote(a,b.dc,&b);evidence(v);
        if(v.shift!=0){r.state=State::Unknown;return r;}
        m_anchor=anchor(n-15,n);m_ready=true;m_offset=0;m_candidate=-1;m_streak=m_unknown=m_localFrames=0;
        m_priorLast=w.last;m_stableRun=3;r.segment=++m_segment;r.newReference=true;
        r.offset=0;r.state=State::Stable;return r;
    }
    m_localFrames+=256;
    auto v=vote(m_anchor,w.dc);evidence(v);
    if(v.shift>=0 && v.shift==m_offset){
        m_candidate=-1;m_streak=m_unknown=0;++m_stableRun;
        if(m_stableRun>=3)m_priorLast=w.last;
        if(m_stableRun>=15 && m_localFrames>=m_refreshFrames){
            auto next=anchor(n-15,n);auto link=vote(m_anchor,next.dc,&next);
            if(link.shift==m_offset){
                for(auto &adc:next.dc)std::rotate(adc.begin(),adc.begin()+m_offset,adc.end());
                m_anchor=std::move(next);m_localFrames=0;r.anchorUpdated=true;
            }else{r.state=State::Unknown;m_ready=false;m_windows.clear();return r;}
        }
        r.offset=m_offset;r.state=m_offset?State::Shifted:State::Stable;return r;
    }
    r.state=State::Unknown;m_stableRun=0;
    if(++m_unknown>=15){m_ready=false;m_windows.clear();m_priorLast=-1;return r;}
    if(v.shift<0){m_candidate=-1;m_streak=0;return r;}
    if(m_candidate!=v.shift){m_candidate=v.shift;m_streak=0;m_candidateFirst=w.first;}
    if(++m_streak<3)return r;
    // Require local before/after corroboration; slow crossings against an aging
    // anchor are not evidence of an abrupt cyclic change.
    int prior=-1;for(int i=2;i<n-3;++i)if(m_windows[i].last==m_priorLast)prior=i;
    if(prior<0)return r;
    const auto left=anchor(prior-2,prior+1),right=anchor(n-3,n);
    const auto direct=vote(left,right.dc,&right);evidence(direct);
    const int delta=(m_candidate-m_offset+4)%4;
    if(direct.shift!=delta)return r;
    r.delta=delta;r.changeWindowFirst=m_candidateFirst;r.rotation=true;r.offset=m_offset=m_candidate;
    r.state=m_offset?State::Shifted:State::Stable;m_streak=m_unknown=0;m_stableRun=3;m_priorLast=w.last;return r;
}
}
