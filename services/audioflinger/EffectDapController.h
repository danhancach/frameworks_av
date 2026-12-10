/*
 * Sony Dolby DAP coordination for AudioFlinger (pdx237).
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <utils/Mutex.h>

#include <atomic>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "IAfEffect.h"
#include "IAfThread.h"

namespace android {

class EffectDapDmsClient;

class AudioFlinger;

class EffectDapController {
public:
    static EffectDapController* instance();
    static void create(AudioFlinger* audioFlinger);
    static void onAudioFlingerReady();
    static void destroy();

    static bool isMusicListenerEffect(const sp<IAfEffectBase>& effect);
    static bool isDlbVolumeListenerEffect(const sp<IAfEffectBase>& effect);
    static bool isDapEffect(const sp<IAfEffectBase>& effect);

    void effectCreated(const sp<IAfEffectModule>& effect, const sp<IAfThreadBase>& thread);
    void effectReleased(const sp<IAfEffectModule>& effect);
    void effectSuspended(const sp<IAfEffectBase>& effect, bool suspended);

    void updateBypassFromProperty();
    void updateBypassFromDolbyHalState(bool dolbyOn);
    void updateBypassFromDseeHalState(bool dseeOn);
    void onUpmixHeadphoneMode(int mode);
    int upmixHeadphoneMode() const;
    void on360RaContents(bool active);
    void onUpmixPlayingPkg(uid_t uid, const char* packageName);
    void onSomcAppLists(const char* prioritizedApps, const char* excludedApps);
    void onSomcPrioritizedApps(const char* prioritizedApps);
    void onSomcExcludedApps(const char* excludedApps);
    // SE doi danh sach app uu tien (exclude/user): refresh ngay ca khi cung pkg dang phat.
    void onEffectPriorityListsChanged();
    bool isDseeHalOn() const;
    bool isDseePkgSupported(const std::string& pkg) const;
    bool queryDseeStreamInfo(const std::string& pkg, int* outFormat, int* outBitrate);
    sp<IAfEffectModule> globalDapEffect();
    void onGlobalMixChainAttached(const sp<IAfPlaybackThread>& thread,
                                  const sp<IAfEffectChain>& chain);

    void startPropertyWatcher();
    void stopPropertyWatcher();
    bool propertyWatcherRunning() const;
    void syncDseeStateFromHalOnce();

private:
    EffectDapController();

    static bool isUpmixEffect(const sp<IAfEffectBase>& effect);
    static bool isDseeEffect(const sp<IAfEffectBase>& effect);
    void updateEffectPriority_l();
    bool queryHalUpmixSupported(bool* outSupported) const;
    bool isPlayingPkgPrioritized_l() const;
    status_t setSkipEffectProcess_l(const sp<IAfEffectModule>& effect, bool skip);
    status_t setBypass_l(bool bypass);
    void applyBypassState_l(bool dolbyOn);
    void updateBypassFromProperty_l();
    void finishRoutingUpdate_l(bool dolbyOn);
    bool consumeInvalidateAfterUnlock_l();
    void runAfterRoutingUpdate(bool shouldInvalidate, int sleepBeforeUsOverride = -1);
    void finishUpmixPriorityRefresh(uid_t expectedUid, const std::string& expectedPkg,
                                    bool forceHalQuery = false);

    void connectDmsIfNeeded(const sp<IAfThreadBase>& thread);
    void applyDapParamUpdate_l(const std::vector<uint8_t>& params);

    static EffectDapController* sInstance;

    AudioFlinger* mAudioFlinger = nullptr;

    std::unique_ptr<EffectDapDmsClient> mDmsClient;

    sp<IAfEffectModule> mDapEffect;
    audio_io_handle_t mLastPregainSeedIo = AUDIO_IO_HANDLE_NONE;
    sp<IAfEffectModule> mUpmixEffect;
    sp<IAfEffectModule> mDseeEffect;
    int mUpmixHeadphoneMode = 0;
    bool m360raContents = false;
    bool mUpmixSupportedPkg = false;
    uid_t mPlayingPkgUid = static_cast<uid_t>(-1);
    std::string mPlayingPkgName;
    std::vector<std::string> mPrioritizedApps;
    std::vector<std::string> mExcludedApps;
    wp<IAfPlaybackThread> mDapPlaybackThread;
    mutable Mutex mLock;
    bool mBypassed = true;
    bool mDolbyHalOn = false;
    bool mDolbyHalStateKnown = false;
    bool mDseeHalOn = false;
    bool mEffectiveDolbyRoute = false;
    bool mEffectiveDseeRoute = false;
    bool mEffectiveRoutingInitialized = false;
    bool mInvalidateMusicAfterUnlock = false;

    std::atomic<bool> mPropWatchRunning{false};
    std::atomic<bool> mDseeAudioEnabled{false};
    mutable Mutex mDseeCacheLock;
    std::vector<std::string> mDseeExcludedAppsCache;
    std::unordered_map<std::string, std::pair<int, int>> mDseeCmdCache;
    std::atomic<int64_t> mDseeLastQueryNs{0};
    bool mPropWatchStarted = false;
    pthread_t mPropWatchThread{};
};

} // namespace android
