#pragma once

#include <stdbool.h>
#include <stdint.h>

#define SWITCH2_AXIS_CENTER 2048
#define SWITCH2_AXIS_MAX 4095

/* Buttons keep the bit layout of the Pro2 input report:
 *   byte 0: Y X B A - - R ZR
 *   byte 1: minus plus RS LS home capture C -
 *   byte 2: down up right left - - L ZL
 *   byte 3: GR GL */
#define SWITCH2_BUTTON_MASK 0x03cf7fcfu

typedef struct {
    uint32_t buttons;
    uint16_t lx;
    uint16_t ly;
    uint16_t rx;
    uint16_t ry;
} switch2_state_t;

void switch2_state_reset(switch2_state_t *state);

/* Latest controller state, shared between the BLE and USB tasks. */
void switch2_state_store_live(const switch2_state_t *state);
bool switch2_state_get_live(switch2_state_t *out_state, uint32_t *out_updates, int64_t *out_age_us);
uint32_t switch2_state_live_millihz(void);
void switch2_state_clear_live(void);
