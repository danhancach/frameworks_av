/*
 * Extra AudioFlinger Dolby logs when persist.audio.dolby.debug=1.
 * persist.vendor.dolby.debug is vendor_default_prop and is denied to audioserver.
 */
#pragma once

#include <cutils/properties.h>

namespace android {

static inline bool dolbyDebugEnabled() {
    char value[PROPERTY_VALUE_MAX] = {};
    property_get("persist.audio.dolby.debug", value, "0");
    return value[0] == '1' || value[0] == 't' || value[0] == 'T';
}

} // namespace android
