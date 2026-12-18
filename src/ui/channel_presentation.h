#pragma once

#include <QColor>
#include "core/observation_group.h"

namespace ccv2 {

inline QString channelDisplayName(ObservationChannel channel)
{
    return channel.slot < 0 ? QStringLiteral("ADC %1").arg(channel.adc)
                            : QStringLiteral("ADC %1 · R%2").arg(channel.adc).arg(channel.slot);
}

// Only the Spike detector applies a manual offset to lane IDs. UI labels and
// colors always refer to the source slot, never a presumed physical electrode.
inline ObservationChannel sourceChannelForLane(int id, bool tdm, int offset = 0)
{
    if (id < 0 || id >= kChannelsTotal * (tdm ? kTdmPhaseCount : 1)) return {};
    return tdm ? ObservationChannel{id/kTdmPhaseCount, tdmPhaseForFrame(id-offset)}
               : ObservationChannel{id,-1};
}

inline QColor channelSignalColor(ObservationChannel channel, const QColor &background)
{
    static constexpr QRgb dark[]{0xff87c4af,0xffa5b6de,0xff83bacd,0xffe2b976,
                                 0xffc9a4bc,0xffb9c594,0xff9dd3ca,0xffc7ab96};
    static constexpr QRgb light[]{0xff236d59,0xff525e98,0xff226984,0xff805721,
                                  0xff884d77,0xff566c2e,0xff216f71,0xff86563a};
    const int adc=qMax(0,channel.adc);
    const int index=channel.slot<0 ? ((adc^(adc>>3)^(adc>>6))&7) : channel.slot%kTdmPhaseCount;
    return QColor::fromRgb(background.lightness()>145 ? light[index] : dark[index]);
}

} // namespace ccv2
