#pragma once
#include "core/constants.h"
#include <QString>
#include <cmath>
#include <algorithm>
#include <QVector>

namespace ccv2 {
enum class SpectrumUnit { Dbfs, DbvDensity, NvDensity };
inline QString spectrumKey(SpectrumUnit u){
    return u==SpectrumUnit::Dbfs?"dbfs":u==SpectrumUnit::DbvDensity?"dbv_sqrt_hz":"nv_sqrt_hz";
}
inline SpectrumUnit spectrumUnit(const QString &key){
    if(key=="density" || key=="nv_sqrt_hz")return SpectrumUnit::NvDensity;
    if(key=="psd_db" || key=="dbv_sqrt_hz")return SpectrumUnit::DbvDensity;
    return SpectrumUnit::Dbfs;
}
inline QString unitSymbol(SpectrumUnit u){
    return u==SpectrumUnit::Dbfs?QStringLiteral("dBFS"):
           u==SpectrumUnit::DbvDensity?QStringLiteral("dBV/√Hz"):QStringLiteral("nV/√Hz");
}
// Input is always the one-sided ADC-output PSD in dB re 1 V²/Hz.
// Only a tone spectrum uses the window ENBW. Full scale is a Vref-pp sine.
inline double spectrumValue(SpectrumUnit unit,double shiftedDb){
    return unit==SpectrumUnit::NvDensity?1e9*std::pow(10.,shiftedDb/20.):std::max(-300.,shiftedDb);
}
struct SpectrumScale {
    SpectrumUnit unit=SpectrumUnit::Dbfs;
    bool input=false;
    double gain=1,enbw=1;
    bool logNv=true;
    bool logAxis() const { return unit==SpectrumUnit::NvDensity && logNv; }
    double offset() const {
        if(unit==SpectrumUnit::Dbfs)return 10*std::log10(enbw/(kVref*kVref/8));
        return input?-20*std::log10(gain):0.;
    }
    double value(double db) const {
        return spectrumValue(unit,db+offset());
    }
    QString label() const {
        return (input && unit!=SpectrumUnit::Dbfs?QStringLiteral("输入等效 "):QStringLiteral("ADC "))+unitSymbol(unit);
    }
};
// Coordinates are log10(nV/sqrt(Hz)); labels remain physical ASD values.
inline QVector<double> densityTicks(double lo,double hi,int divisions){
    QVector<double> ticks;
    const int step=std::max(1,int(std::ceil((hi-lo)/std::max(1,divisions))));
    const bool fine=(hi-lo)*3<=divisions;
    for(int e=int(std::floor(lo));e<=int(std::ceil(hi));++e){
        if(e%step)continue;
        for(double m:{1.,2.,5.}){
            if(!fine && m!=1)continue;
            const double v=e+std::log10(m);
            if(v>=lo-1e-12 && v<=hi+1e-12)ticks<<v;
        }
    }
    return ticks;
}
}
