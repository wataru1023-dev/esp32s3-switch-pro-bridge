#include "report_mapper.h"

#include "gamepad_axis_math.h"

void report_mapper_build(const switch2_state_t *state, uint8_t report[SWITCH_LEGACY_REPORT_SIZE])
{
    static uint8_t sequence;

    hid_report_make_switch_legacy_neutral(report);
    report[1] = sequence++;
    /* Both controllers use the same button bits in these three bytes. */
    report[3] = (uint8_t)(state->buttons & 0xcf);
    report[4] = (uint8_t)((state->buttons >> 8) & 0x3f);
    report[5] = (uint8_t)((state->buttons >> 16) & 0xcf);
    gamepad_axis_pack_pair(report + 6, gamepad_axis_snap_center(state->lx),
                           gamepad_axis_snap_center(state->ly));
    gamepad_axis_pack_pair(report + 9, gamepad_axis_snap_center(state->rx),
                           gamepad_axis_snap_center(state->ry));
}
