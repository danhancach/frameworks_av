/*
 * Sony Effect priority preset list (SoundEnhancement whitelist).
 * Stock APK/HAL expect exactly 33 preset package names.
 */
#pragma once

#include <utils/String8.h>

// If HAL returns empty/invalid preset for audio_playback_effect_supported_apps_preset,
// fill from /vendor/etc/audio_app_white_list.xml (first 33 entries).
android::String8 sonySupplementEffectPriorityGetParameters(const android::String8& keys,
                                                           const android::String8& halOut);
