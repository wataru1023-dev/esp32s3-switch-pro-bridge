#pragma once

#include "hid_report.h"
#include "switch2_state.h"

/* Build Switch Pro input report 0x30. GL, GR and C have no Switch Pro equivalent. */
void report_mapper_build(const switch2_state_t *state, uint8_t report[SWITCH_LEGACY_REPORT_SIZE]);
