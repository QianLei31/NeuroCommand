#pragma once
#include "core/constants.h"
#include <QByteArray>
#include <QtEndian>

namespace ccv2 {
// Only transport and files vary in width. Internal queues retain one 32-bit
// little-endian slot per sample, with the ORIGINAL counter (no synthetic bits).
inline bool validWordBytes(int n) { return n == 2 || n == 4; }
inline int wireFrameBytes(int n) { return kChannelsTotal * n; }
inline int counterBits(int n, bool tagged=false) { return n == 2 && !tagged ? 4 : 20; }
inline quint32 counterMask(int n) { return n == 2 ? 15u : 0xfffffu; }
// /28: each group of eight wire words carries a low-nibble-first copy
// of {12'hA5D, accepted_frame_counter[19:0]}. No DMA header.
inline bool readD28Counter(const char *frame, quint32 &counter) {
    quint32 first=0;
    for (int g=0;g<32;++g) {
        quint32 tag=0;
        for(int j=0;j<8;++j) tag |= quint32(quint8(frame[(8*g+j)*2+1]) >> 4) << (4*j);
        if(g==0) { if((tag>>20)!=0xa5du)return false; first=tag; }
        else if(tag!=first)return false;
    }
    counter=first & 0xfffffu;
    return true;
}
inline QByteArray expandWireWords(const QByteArray &wire, int n, bool tagged=false) {
    if(tagged) {
        if(n!=2 || wire.size()%512)return {};
        QByteArray out(wire.size()*2, Qt::Uninitialized);
        const char *src=wire.constData(); char *dst=out.data();
        for(qsizetype pos=0;pos<wire.size();pos+=512) {
            quint32 count;
            if(!readD28Counter(src+pos,count))return {};
            for(int c=0;c<256;++c)
                qToLittleEndian<quint32>((count<<12)|(qFromLittleEndian<quint16>(src+pos+2*c)&4095u),dst+pos*2+4*c);
        }
        return out;
    }
    if (n == 4) return wire;
    Q_ASSERT(n == 2 && wire.size()%2 == 0);
    QByteArray out(wire.size()*2, Qt::Uninitialized);
    char *dst=out.data(); const char *src=wire.constData();
    for (qsizetype i=0;i<wire.size()/2;++i)
        qToLittleEndian<quint32>(qFromLittleEndian<quint16>(src+2*i),dst+4*i);
    return out;
}
inline QByteArray packWireWords(const QByteArray &canonical, int n, bool tagged=false) {
    if(tagged) {
        if(n!=2 || canonical.size()%kFrameBytes)return {};
        QByteArray out(canonical.size()/2, Qt::Uninitialized);
        const char *src=canonical.constData(); char *dst=out.data();
        for(qsizetype pos=0;pos<canonical.size();pos+=kFrameBytes) {
            const quint32 count=qFromLittleEndian<quint32>(src+pos)>>12;
            const quint32 tag=0xa5d00000u|count;
            for(int c=0;c<256;++c) {
                const quint32 word=qFromLittleEndian<quint32>(src+pos+4*c);
                if((word>>12)!=count)return {};
                qToLittleEndian<quint16>(quint16((word&4095u)|(((tag>>(4*(c%8)))&15u)<<12)),dst+pos/2+2*c);
            }
        }
        return out;
    }
    if (n == 4) return canonical;
    Q_ASSERT(n == 2 && canonical.size()%4 == 0);
    QByteArray out(canonical.size()/2, Qt::Uninitialized);
    char *dst=out.data(); const char *src=canonical.constData();
    for (qsizetype i=0;i<out.size()/2;++i)
        qToLittleEndian<quint16>(quint16(qFromLittleEndian<quint32>(src+4*i)),dst+2*i);
    return out;
}
}
