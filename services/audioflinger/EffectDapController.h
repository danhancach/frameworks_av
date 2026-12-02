/*
 * Sony Dolby DAP coordination for AudioFlinger (pdx237).
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <utils/Mutex.h>

#include <atomic>
#include <memory>
#include <string>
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
    bool requestPregainPrep();
    sp<IAfEffectModule> globalDapEffect();
    void preparePregainForMusicListener(const sp<IAfPlaybackThread>& mlThread);
    void onGlobalMixChainAttached(const sp<IAfPlaybackThread>& thread,
                                  const sp<IAfEffectChain>& chain);
    void finishDapRestartOnHostThread();
    bool consumePendingMlVolumeResync(const sp<IAfPlaybackThread>& thread);
    bool runPendingDapPregainOnMixThread(const sp<IAfPlaybackThread>& mixThread);

    void startPropertyWatcher();
    void stopPropertyWatcher();
    bool propertyWatcherRunning() const;

private:
    EffectDapController();

    static bool isDapEffect(const sp<IAfEffectBase>& effect);
    static bool isUpmixEffect(const sp<IAfEffectBase>& effect);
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
    void finishUpmixPriorityRefresh(uid_t expectedUid, const std::string& expectedPkg);
    void finishDapRestartForPregain_l();
    void executePregainPrep_l(const sp<IAfPlaybackThread>& mlThread);
    void runPregainPrepSync(const sp<IAfPlaybackThread>& mlThread,
                             const sp<IAfPlaybackThread>& dapThread);
    void runDeferredPregainPrep();
    bool consumePendingDapPregPrep_l(const sp<IAfPlaybackThread>& thread);
    void onDapPregPrepComplete_l();

    void connectDmsIfNeeded(const sp<IAfThreadBase>& thread);
    void applyDapParamUpdate_l(const std::vector<uint8_t>& params);

    static EffectDapController* sInstance;

    AudioFlinger* mAudioFlinger = nullptr;

    std::unique_ptr<EffectDapDmsClient> mDmsClient;

    sp<IAfEffectModule> mDapEffect;
    sp<IAfEffectModule> mUpmixEffect;
    int mUpmixHeadphoneMode = 0;
    bool m360raContents = false;
    bool mUpmixSupportedPkg = false;
    uid_t mPlayingPkgUid = static_cast<uid_t>(-1);
    std::string mPlayingPkgName;
    std::vector<std::string> mPrioritizedApps;
    std::vector<std::string> mExcludedApps;
    wp<IAfPlaybackThread> mDapPlaybackThread;
    wp<IAfPlaybackThread> mPendingMlVolumeResync;
    wp<IAfPlaybackThread> mPendingMlPregPrep;
    wp<IAfPlaybackThread> mPendingDapPregPrep;
    wp<IAfPlaybackThread> mPendingMlForResync;
    mutable Mutex mLock;
    bool mBypassed = true;
    bool mDolbyHalOn = false;
    bool mDolbyHalStateKnown = false;
    bool mDseeHalOn = false;
    bool mEffectiveDolbyRoute = false;
    bool mEffectiveDseeRoute = false;
    bool mEffectiveRoutingInitialized = false;
    bool mInvalidateMusicAfterUnlock = false;
    nsecs_t mLastPregPrepNs = 0;

    std::atomic<bool> mPropWatchRunning{false};
    bool mPropWatchStarted = false;
    pthread_t mPropWatchThread{};
};

} // namespace android
