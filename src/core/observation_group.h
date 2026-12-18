#pragma once

#include <QObject>
#include <QVector>
#include "core/constants.h"
#include "core/channel_routing.h"

namespace ccv2 {

struct ObservationChannel {
    int adc=-1;
    int slot=-1; // -1 = whole ADC; in TDM expand to the page's selected slots
    bool operator==(const ObservationChannel &o) const {return adc==o.adc && slot==o.slot;}
    bool valid() const {return adc>=0 && adc<kChannelsTotal && slot>=-1 && slot<kTdmPhaseCount;}
    int relativeId() const {return slot<0?adc:adc*kTdmPhaseCount+slot;}
};

// Display-only. Never shares storage with ChannelAddressState or TriggerConfig.
class ObservationGroup : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    const QVector<ObservationChannel> &channels() const {return m_channels;}
    ObservationChannel focusedChannel() const {return m_focus;}
    void setChannels(const QVector<ObservationChannel> &channels){
        QVector<ObservationChannel> next;
        for(const auto &ch:channels)if(ch.valid() && !next.contains(ch))next.append(ch);
        if(next==m_channels)return;
        m_channels=std::move(next);emit changed();
    }
    void add(const QVector<ObservationChannel> &channels){
        auto next=m_channels;next+=channels;setChannels(next);
    }
    QVector<int> adcs(bool tdm) const {
        QVector<int> out;
        for(const auto &ch:m_channels)if((tdm || ch.slot<0) && !out.contains(ch.adc))out.append(ch.adc);
        return out;
    }
    QVector<int> withFocus(QVector<int> display,bool tdm,int limit,bool mayReplaceLast) const {
        if (!m_focus.valid() || (m_focus.slot>=0)!=tdm) return display;
        if (mayReplaceLast && display.size()>limit) display.resize(limit);
        if (display.contains(m_focus.adc)) return display;
        if (display.size()>=limit) {
            if (!mayReplaceLast) return display;
            display.resize(limit-1);
        }
        display.prepend(m_focus.adc);
        return display;
    }
    bool includes(int adc,int slot) const {
        return m_channels.contains({adc,-1}) || m_channels.contains({adc,slot});
    }
    QVector<int> slotsFor(int adc,bool pair02) const {
        QVector<int> out;
        const auto pair=tdmLocalElePair(pair02);
        for(int s=0;s<kTdmPhaseCount;++s)
            if(m_channels.contains({adc,s}) || ((s==pair.first || s==pair.second) && m_channels.contains({adc,-1})))
                out.append(s);
        return out;
    }
    void focus(ObservationChannel channel,bool tdm){
        if(!channel.valid() || (channel.slot>=0)!=tdm)return;
        m_focus=channel;emit focused(channel.relativeId(),tdm);
    }
signals:
    void changed();
    void focused(int relativeId,bool tdm);
private:
    QVector<ObservationChannel> m_channels;
    ObservationChannel m_focus;
};

} // namespace ccv2
