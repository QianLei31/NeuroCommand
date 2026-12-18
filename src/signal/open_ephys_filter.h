#pragma once
#include "third_party/open_ephys/Dsp/Butterworth.h"
#include "third_party/open_ephys/Dsp/SmoothedFilter.h"
#include <memory>
#include <stdexcept>

namespace ccv2 {
// Exactly the filter class, order, realization and one-sample parameter transition
// used by Open Ephys GUI v1.0.2. A direct float path (no baseline subtraction).
class OpenEphysBandpass {
public:
    using Filter=Dsp::SmoothedFilterDesign<Dsp::Butterworth::Design::BandPass<2>,1,Dsp::DirectFormII>;
    OpenEphysBandpass(double fs,double low,double high):m_fs(fs),m_low(low),m_high(high){reset();}
    void parameters(double fs,double low,double high){
        if(!(std::isfinite(fs)&&low>=0.1&&low<high&&high<fs/2))throw std::invalid_argument("Invalid Open Ephys cutoff frequencies");
        m_fs=fs;m_low=low;m_high=high;
        Dsp::Params p;p[0]=fs;p[1]=2;p[2]=(high+low)/2;p[3]=high-low;m_filter->setParams(p);
    }
    void reset(){m_filter=std::make_unique<Filter>(1);parameters(m_fs,m_low,m_high);}
    float process(float value){float *p=&value;m_filter->process(1,&p);return value;}
    void process(float *values,int n){m_filter->process(n,&values);}
private:
    double m_fs,m_low,m_high;
    std::unique_ptr<Filter> m_filter;
};
}
