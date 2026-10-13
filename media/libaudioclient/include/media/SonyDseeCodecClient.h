/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Notify Sony PAL DSEE of the active audio codec client.
 * PAL dsee_set_parameters reads:
 *   codec_client_uid, codec_client_state, codec_format, codec_bitrate
 */
#pragma once

#include <media/AudioParameter.h>
#include <media/AudioSystem.h>
#include <system/audio.h>
#include <utils/Log.h>
#include <strings.h>

namespace android {

inline audio_format_t sonyDseeMimeToFormat(const char* mime) {
    if (mime == nullptr) {
        return AUDIO_FORMAT_DEFAULT;
    }
    if (strcasecmp(mime, "audio/mpeg") == 0) return AUDIO_FORMAT_MP3;
    if (strcasecmp(mime, "audio/mpeg-L1") == 0) return AUDIO_FORMAT_MP3;
    if (strcasecmp(mime, "audio/mpeg-L2") == 0) return AUDIO_FORMAT_MP2;
    if (strcasecmp(mime, "audio/mp4a-latm") == 0) return AUDIO_FORMAT_AAC;
    if (strcasecmp(mime, "audio/aac") == 0) return AUDIO_FORMAT_AAC;
    if (strcasecmp(mime, "audio/raw") == 0) return AUDIO_FORMAT_PCM_16_BIT;
    if (strcasecmp(mime, "audio/flac") == 0) return AUDIO_FORMAT_FLAC;
    if (strcasecmp(mime, "audio/vorbis") == 0) return AUDIO_FORMAT_VORBIS;
    if (strcasecmp(mime, "audio/opus") == 0) return AUDIO_FORMAT_OPUS;
    if (strcasecmp(mime, "audio/ac3") == 0) return AUDIO_FORMAT_AC3;
    if (strcasecmp(mime, "audio/eac3") == 0) return AUDIO_FORMAT_E_AC3;
    if (strcasecmp(mime, "audio/eac3-joc") == 0) return AUDIO_FORMAT_E_AC3_JOC;
    if (strcasecmp(mime, "audio/ac4") == 0) return AUDIO_FORMAT_AC4;
    if (strcasecmp(mime, "audio/alac") == 0) return AUDIO_FORMAT_ALAC;
    if (strcasecmp(mime, "audio/amr") == 0) return AUDIO_FORMAT_AMR_NB;
    if (strcasecmp(mime, "audio/amr-wb") == 0) return AUDIO_FORMAT_AMR_WB;
    return AUDIO_FORMAT_DEFAULT;
}

inline void sonyDseeNotifyCodecClient(uid_t uid, const char* mime, int32_t bitrate, bool on) {
    if (mime == nullptr || strncmp(mime, "audio/", 6) != 0) {
        return;
    }
    const audio_format_t fmt = sonyDseeMimeToFormat(mime);
    AudioParameter param;
    param.addInt(String8("codec_client_uid"), static_cast<int>(uid));
    param.addInt(String8("codec_client_state"), on ? 1 : 0);
    param.addInt(String8("codec_format"), static_cast<int>(fmt));
    param.addInt(String8("codec_bitrate"), bitrate > 0 ? bitrate : 0);
    const status_t st = AudioSystem::setParameters(param.toString());
    ALOGD("SonyDseeCodecClient uid=%u mime=%s fmt=0x%x br=%d on=%d st=%d",
          static_cast<unsigned>(uid), mime, fmt, bitrate, on ? 1 : 0, st);
}

}  // namespace android
