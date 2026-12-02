/*
 * Sony 360 Reality Audio routing hooks (stock AudioPolicyManager extensions).
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <string>
#include <system/audio.h>

namespace android {

class AudioPolicyClientInterface;

bool sony360RaEnabled();
bool sony360RaUpmixModeActive(AudioPolicyClientInterface* client);
bool sony360RaContentsActive(AudioPolicyClientInterface* client);
bool sonyUses360RaEffectRouting(AudioPolicyClientInterface* client);
void sony360RaForceMixerRoutingFlags(audio_output_flags_t* flags);
bool sonyIs360RaChannelMask(audio_channel_mask_t mask);
bool sonyIsUpmixApplicable(AudioPolicyClientInterface* client);
bool sonyCheckUpmixIsApplicable(AudioPolicyClientInterface* client, audio_stream_type_t stream,
                                const audio_config_t* config, audio_output_flags_t flags);
void sony360RaAdjustOutputFlags(AudioPolicyClientInterface* client, audio_stream_type_t stream,
                                const audio_config_t* config, audio_output_flags_t* flags);
void sonySet360RaContents(AudioPolicyClientInterface* client, bool active);
void sonyUpdate360RaContentsForConfig(AudioPolicyClientInterface* client,
                                        audio_stream_type_t stream, const audio_config_t* config);
void sonyUpdate360RaContentsForClient(AudioPolicyClientInterface* client,
                                      audio_stream_type_t stream,
                                      audio_channel_mask_t channelMask, bool starting);
void sonyNotifyUpmixPlayingPkg(AudioPolicyClientInterface* client, audio_io_handle_t io, uid_t uid);
std::string sonyPackageNameForUid(uid_t uid);

}  // namespace android
