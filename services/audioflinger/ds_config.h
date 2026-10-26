/*
 * Dolby DAP effect parameter IDs (vendor/libswdap / daxService).
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>

#define EFFECT_PARAM_SET_BYPASS           0x00010005
#define EFFECT_PARAM_SKIP_HARD_BYPASS     0x0001000a

// vendor.dolby.hardware.dms@2.0 getIntParam IDs (stock audioserver cache strings).
enum {
    DMS_INT_PARAM_DOLBY_EFFECT_ON = 0,
    DMS_INT_PARAM_DOLBY_CONTENTS = 1,
    DMS_INT_PARAM_DOLBY_PRIORITIZED = 2,
};
