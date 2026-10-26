/*
 * Debounced music-track invalidate for Sony Dolby/DSEE routing (stock libar-pal behavior).
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

namespace android {

class AudioFlinger;

void scheduleSonyMusicRoutingInvalidate(AudioFlinger* audioFlinger,
                                       bool invalidateAll = false,
                                       int sleepBeforeUsOverride = -1);
void shutdownSonyMusicRoutingInvalidate();

}  // namespace android
