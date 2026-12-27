#pragma once

#include <stdint.h>

#define GAMEPAD_AXIS_DEADZONE 64u
#define GAMEPAD_AXIS_PRO2_FULL_SCALE_RANGE 1600u

/* Rescale a raw Pro2 axis around its center to the full 0..4095 range. */
uint16_t gamepad_axis_normalize(uint16_t value, uint16_t center);
/* Hold near-center values at exactly 2048. */
uint16_t gamepad_axis_snap_center(uint16_t value);
void gamepad_axis_pack_pair(uint8_t out[3], uint16_t x, uint16_t y);
