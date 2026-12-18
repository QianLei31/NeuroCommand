#pragma once

#include "core/constants.h"

namespace ccv2::spikepage {
constexpr int across=8;
constexpr int adcCount=across*across;
constexpr int pages=kChannelsTotal/adcCount;
constexpr int page(int adc){return adc/adcCount;}
constexpr int firstAdc(int p){return p*adcCount;}
constexpr int adcAt(int p,int row,int col){return firstAdc(p)+row*across+col;}
}
