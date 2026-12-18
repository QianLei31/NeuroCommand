#pragma once

#include <QByteArray>
#include <QVector>
#include <atomic>
#include <deque>
#include <limits>
#include "core/stream_block_info.h"

namespace ccv2 {
constexpr int kArrayMinFft=2048, kArrayMaxFft=16384, kArrayMaxLaneSamples=32768;

struct SpectrumBlock {
    QByteArray bytes;
    int offset=0, frames=0;
};

// One bounded, contiguous interval in source-frame coordinates. Snapshots
// share immutable blocks with the producer instead of copying a whole window.
struct SpectrumHistory {
    std::deque<SpectrumBlock> blocks;
    int frames=0;
    qint64 next=-1;
    quint64 revision=0;
    void clear();
    void trim(int capacity);
    void append(const QByteArray &bytes,const StreamBlockInfo &info,qint64 dropped,int capacity);
};

struct ArraySpectrum {
    int points=0, rows=0, averages=0;
    double fs=0;
    qint64 first=0, end=0;
    QVector<float> db;  // One-sided ADC PSD, dB re 1 V^2/Hz, row major; zero power is -inf.
    int bins() const {return points/2+1;}
    float at(int row,int bin) const {return db[row*bins()+bin];}
    double low=-180, high=-60;
    double peakDb=-std::numeric_limits<double>::infinity();
    double enbwHz() const { return 1.5*fs/(points-1); } // symmetric Hann
};

ArraySpectrum computeArraySpectrum(const SpectrumHistory &history,int points,int averages,
                                   bool tdm,double frameRate,const std::atomic_bool &cancel);
}
