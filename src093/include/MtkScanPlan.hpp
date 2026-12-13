// SP6: honor native scan scope without changing firmware dwell/power policy.
#pragma once
#include <stdint.h>
namespace MtkScanPlan {
inline bool selected(const uint8_t *bitmap, bool restricted, unsigned channel,
                     unsigned joinChannel) {
    if (!channel || channel > 196) return false;
    if (joinChannel) return channel == joinChannel;
    return !restricted || ((bitmap[channel / 8] & (1U << (channel % 8))) != 0);
}
inline unsigned joinChannel(uint16_t spec) {
    unsigned channel = spec & 0xff;
    unsigned band = spec & 0xf000;
    if (band == 0x1000 && channel >= 1 && channel <= 14) return channel;
    if (band == 0xd000 && channel > 14 && channel <= 196) return channel;
    return 0;
}
}
