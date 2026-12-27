#include "gamepad_axis_math.h"

#include <stdlib.h>
#include "switch2_state.h"

uint16_t gamepad_axis_normalize(uint16_t value, uint16_t center)
{
    int32_t delta = (int32_t)value - center;
    int32_t magnitude = abs((int)delta) - (int32_t)GAMEPAD_AXIS_DEADZONE;
    if (magnitude <= 0) {
        return SWITCH2_AXIS_CENTER;
    }

    int32_t usable = GAMEPAD_AXIS_PRO2_FULL_SCALE_RANGE - GAMEPAD_AXIS_DEADZONE;
    int32_t target = delta < 0 ? SWITCH2_AXIS_CENTER : SWITCH2_AXIS_MAX - SWITCH2_AXIS_CENTER;
    int32_t scaled = (magnitude * target + usable / 2) / usable;
    if (scaled > target) {
        scaled = target;
    }
    return (uint16_t)(SWITCH2_AXIS_CENTER + (delta < 0 ? -scaled : scaled));
}

uint16_t gamepad_axis_snap_center(uint16_t value)
{
    return abs((int)value - SWITCH2_AXIS_CENTER) <= (int)GAMEPAD_AXIS_DEADZONE ?
        SWITCH2_AXIS_CENTER : value;
}

void gamepad_axis_pack_pair(uint8_t out[3], uint16_t x, uint16_t y)
{
    out[0] = (uint8_t)x;
    out[1] = (uint8_t)(((x >> 8) & 0x0f) | ((y & 0x0f) << 4));
    out[2] = (uint8_t)(y >> 4);
}
