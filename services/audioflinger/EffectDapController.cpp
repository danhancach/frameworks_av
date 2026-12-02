/*
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "EffectDapController"

#include "EffectDapController.h"

#include "AudioFlinger.h"
#include "EffectDapDmsClient.h"

#include <cutils/properties.h>
#include <binder/PermissionController.h>
#include <media/AudioEffect.h>
#include <media/AudioParameter.h>
#include <strings.h>
#include <vector>
#include <string>
#include <sys/system_properties.h>
#include <unistd.h>
#include <utils/Log.h>

#include "ds_config.h"
#include "SonyRoutingInvalidate.h"

namespace android {

namespace {

constexpr const char* kDolbyEnabledProp = "persist.audio.dolby.enabled";
constexpr nsecs_t kPregPrepMinIntervalNs = 50 * 1000000LL; // 50 ms debounce

void* dolbyPropertyWatchEntry(void* /*arg*/) {
    ALOGI("sony dolby bypass watcher started");
    uint32_t serial = 0;
    const prop_info* pi = nullptr;
    while (EffectDapController::instance() != nullptr &&
            EffectDapController::instance()->propertyWatcherRunning()) {
        if (pi == nullptr) {
            pi = __system_property_find(kDolbyEnabledProp);
            if (pi == nullptr) {
                usleep(500000);
                continue;
            }
        }
        uint32_t newSerial = serial;
        const timespec timeout = {0, 250000000};
        if (__system_property_wait(pi, serial, &newSerial, &timeout)) {
            serial = newSerial;
            if (EffectDapController* ctrl = EffectDapController::instance()) {
                ctrl->updateBypassFromProperty();
            }
        }
    }
    return nullptr;
}

static std::string resolvePackageNameForUid(uid_t uid) {
    if (uid == 0 || uid == static_cast<uid_t>(-1)) {
        return {};
    }
    Vector<String16> packages;
    PermissionController permissionController;
    permissionController.getPackagesForUid(uid, packages);
    if (!packages.isEmpty()) {
        return String8(packages[0]).c_str();
    }
    return {};
}

static std::vector<std::string> parseSomcPkgList(const char* list) {
    std::vector<std::string> out;
    if (list == nullptr || list[0] == '\0') {
        return out;
    }
    const std::string s(list);
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || s[i] == ',' || s[i] == ';') {
            if (i > start) {
                std::string pkg = s.substr(start, i - start);
                while (!pkg.empty() && pkg.front() == ' ') {
                    pkg.erase(0, 1);
                }
                while (!pkg.empty() && pkg.back() == ' ') {
                    pkg.pop_back();
                }
                if (!pkg.empty()) {
                    out.push_back(pkg);
                }
            }
            start = i + 1;
        }
    }
    return out;
}

static bool pkgInSomcList(const std::string& pkg, const std::vector<std::string>& list) {
    if (pkg.empty()) {
        return false;
    }
    for (const auto& entry : list) {
        if (entry == pkg) {
            return true;
        }
    }
    return false;
}

} // namespace

EffectDapController* EffectDapController::sInstance = nullptr;

EffectDapController* EffectDapController::instance() {
    return sInstance;
}

void EffectDapController::create(AudioFlinger* audioFlinger) {
    if (sInstance == nullptr) {
        sInstance = new EffectDapController();
        sInstance->mAudioFlinger = audioFlinger;
    }
}

EffectDapController::EffectDapController() {
    mDmsClient = std::make_unique<EffectDapDmsClient>();
    mDmsClient->setCallbacks(
            [this](const std::vector<uint8_t>& params) {
                Mutex::Autolock _l(mLock);
                applyDapParamUpdate_l(params);
            },
            [this](bool dolbyOn) {
                bool shouldInvalidate = false;
                {
                    Mutex::Autolock _l(mLock);
                    // DMS reports effective processing, which may be OFF while
                    // DSEE owns the DIRECT route. It is only a startup fallback;
                    // never overwrite the user's explicit HAL Dolby state when
                    // the global effect reconnects to a mixer.
                    if (mDolbyHalStateKnown) {
                        return;
                    }
                    mDolbyHalOn = dolbyOn;
                    updateBypassFromProperty_l();
                    shouldInvalidate = consumeInvalidateAfterUnlock_l();
                }
                runAfterRoutingUpdate(shouldInvalidate);
            });
}

void EffectDapController::onAudioFlingerReady() {
    if (sInstance != nullptr) {
        sInstance->startPropertyWatcher();
        if (sInstance->mDmsClient != nullptr) {
            sInstance->mDmsClient->refreshCachedState();
        }
    }
}

void EffectDapController::destroy() {
    if (sInstance != nullptr) {
        sInstance->stopPropertyWatcher();
        if (sInstance->mDmsClient != nullptr) {
            sInstance->mDmsClient->disconnect();
        }
    }
    shutdownSonyMusicRoutingInvalidate();
    delete sInstance;
    sInstance = nullptr;
}

void EffectDapController::startPropertyWatcher() {
    Mutex::Autolock _l(mLock);
    if (mPropWatchRunning.exchange(true)) {
        return;
    }
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_JOINABLE);
    const int rc = pthread_create(&mPropWatchThread, &attr, dolbyPropertyWatchEntry, nullptr);
    pthread_attr_destroy(&attr);
    if (rc == 0) {
        mPropWatchStarted = true;
    } else {
        mPropWatchRunning.store(false);
        ALOGE("%s: pthread_create failed: %d", __func__, rc);
    }
}

void EffectDapController::stopPropertyWatcher() {
    mPropWatchRunning.store(false);
    pthread_t threadToJoin{};
    bool shouldJoin = false;
    {
        Mutex::Autolock _l(mLock);
        shouldJoin = mPropWatchStarted;
        mPropWatchStarted = false;
        threadToJoin = mPropWatchThread;
    }
    if (shouldJoin) {
        pthread_join(threadToJoin, nullptr);
    }
}

bool EffectDapController::propertyWatcherRunning() const {
    return mPropWatchRunning.load();
}

static bool parseDolbyEnabledProp(const char* value) {
    if (value == nullptr || value[0] == '\0' || value[0] == '0') {
        return false;
    }
    if (strcasecmp(value, "false") == 0) {
        return false;
    }
    return true;
}

bool EffectDapController::isDapEffect(const sp<IAfEffectBase>& effect) {
    if (effect == nullptr) {
        return false;
    }
    static const effect_uuid_t kDapType = {
        0x46d279d9, 0x9be7, 0x453d, 0x9d7c, {0xef, 0x93, 0x7f, 0x67, 0x55, 0x87}};
    static const effect_uuid_t kDapSwUuid = {
        0x9d4921da, 0x8225, 0x4f29, 0xaefa, {0x39, 0x53, 0x7a, 0x04, 0xbc, 0xaa}};
    const effect_uuid_t& type = effect->desc().type;
    const effect_uuid_t& uuid = effect->desc().uuid;
    return memcmp(&type, &kDapType, sizeof(effect_uuid_t)) == 0
            || memcmp(&type, &kDapSwUuid, sizeof(effect_uuid_t)) == 0
            || memcmp(&uuid, &kDapSwUuid, sizeof(effect_uuid_t)) == 0;
}

bool EffectDapController::isUpmixEffect(const sp<IAfEffectBase>& effect) {
    if (effect == nullptr) {
        return false;
    }
    static const effect_uuid_t kUpmixUuid = {
        0xeced456e, 0xa166, 0xfcf1, 0x5c7b, {0x44, 0xa2, 0x70, 0x1d, 0xaa, 0x1c}};
    return memcmp(&effect->desc().uuid, &kUpmixUuid, sizeof(effect_uuid_t)) == 0
            || memcmp(&effect->desc().type, &kUpmixUuid, sizeof(effect_uuid_t)) == 0;
}

status_t EffectDapController::setSkipEffectProcess_l(const sp<IAfEffectModule>& effect, bool skip) {
    if (effect == nullptr) {
        return NO_INIT;
    }
    effect->setSkipEffectProcess(skip);
    return NO_ERROR;
}

bool EffectDapController::isPlayingPkgPrioritized_l() const {
    if (pkgInSomcList(mPlayingPkgName, mExcludedApps)) {
        return false;
    }
    return pkgInSomcList(mPlayingPkgName, mPrioritizedApps);
}

bool EffectDapController::queryHalUpmixSupported(bool* outSupported) const {
    if (outSupported == nullptr) {
        return false;
    }
    *outSupported = false;
    AudioFlinger* af = mAudioFlinger;
    if (af == nullptr) {
        return false;
    }
    const String8 result = af->querySonyHalParameters(String8("isUpmixSupportedPkg"));
    if (result.length() == 0) {
        return false;
    }
    AudioParameter param(result);
    int value = 0;
    if (param.getInt(String8("isUpmixSupportedPkg"), value) == NO_ERROR) {
        *outSupported = value != 0;
        ALOGI("%s: Upmix Supported Pkg status cached: HAL=%d", __func__, *outSupported ? 1 : 0);
        return true;
    }
    String8 str;
    if (param.get(String8("isUpmixSupportedPkg"), str) == NO_ERROR) {
        *outSupported = str == "1" || str == "true";
        ALOGI("%s: Upmix Supported Pkg status cached: HAL=%s", __func__, str.c_str());
        return true;
    }
    return false;
}

void EffectDapController::finishUpmixPriorityRefresh(uid_t expectedUid,
                                                     const std::string& expectedPkg) {
    bool needHalQuery = false;
    bool shouldInvalidate = false;
    {
        Mutex::Autolock _l(mLock);
        if (isPlayingPkgPrioritized_l()) {
            ALOGI("%s: Upmix Supported Pkg status cached: prioritized list", __func__);
            mUpmixSupportedPkg = true;
            updateEffectPriority_l();
            char value[PROPERTY_VALUE_MAX] = {};
            property_get(kDolbyEnabledProp, value, "0");
            const bool dolbyOn = mDolbyHalOn || parseDolbyEnabledProp(value);
            finishRoutingUpdate_l(dolbyOn);
            shouldInvalidate = consumeInvalidateAfterUnlock_l();
        } else {
            needHalQuery = true;
        }
    }

    if (needHalQuery) {
        // Truy van HAL ngoai mLock de tranh giu khoa qua Binder/HAL IPC
        bool halSupported = false;
        queryHalUpmixSupported(&halSupported);

        Mutex::Autolock _l(mLock);
        if (mPlayingPkgUid == expectedUid && mPlayingPkgName == expectedPkg) {
            mUpmixSupportedPkg = isPlayingPkgPrioritized_l() || halSupported;
            updateEffectPriority_l();
            char value[PROPERTY_VALUE_MAX] = {};
            property_get(kDolbyEnabledProp, value, "0");
            const bool dolbyOn = mDolbyHalOn || parseDolbyEnabledProp(value);
            finishRoutingUpdate_l(dolbyOn);
            shouldInvalidate = consumeInvalidateAfterUnlock_l();
        }
    }

    runAfterRoutingUpdate(shouldInvalidate);
}

void EffectDapController::updateEffectPriority_l() {
    char value[PROPERTY_VALUE_MAX] = {};
    property_get(kDolbyEnabledProp, value, "0");
    const bool dolbyActive = mDolbyHalOn || parseDolbyEnabledProp(value);
    const bool upmixModeOn = mUpmixHeadphoneMode != 0;
    const bool native360 = m360raContents;
    const bool sonySonyActive = upmixModeOn || mDseeHalOn || native360;
    // Stock: 360 and DSEE share the same Dolby arbitration via effect priority.
    const bool sonyWinsOverDolby = sonySonyActive &&
            (!dolbyActive || mUpmixSupportedPkg);
    const bool dapSkip = native360 || !dolbyActive || sonyWinsOverDolby;
    const bool upmixSkip = !upmixModeOn || (dolbyActive && !native360 && !mUpmixSupportedPkg);

    if (mDapEffect != nullptr) {
        setSkipEffectProcess_l(mDapEffect, dapSkip);
    }
    if (mUpmixEffect != nullptr) {
        setSkipEffectProcess_l(mUpmixEffect, upmixSkip);
    }

    const char* dapStatus = dapSkip ? "dolby non-Prioritized" : "dolby Prioritized";
    const char* upmixStatus = upmixSkip ? "upmix non-Prioritized" : "upmix Prioritized";
  const char* pkgStatus = mUpmixSupportedPkg ? "Upmix Supported Pkg" : "Upmix non-Supported Pkg";
    ALOGI("%s() mode=%d dolby=%d dsee=%d 360ra=%d upmixPkg=%d uid=%u -> %s / %s (%s)",
          __func__, mUpmixHeadphoneMode, dolbyActive ? 1 : 0, mDseeHalOn ? 1 : 0,
          native360 ? 1 : 0, mUpmixSupportedPkg ? 1 : 0, mPlayingPkgUid, dapStatus,
          upmixStatus, pkgStatus);
}

void EffectDapController::onUpmixHeadphoneMode(int mode) {
    Mutex::Autolock _l(mLock);
    if (mUpmixHeadphoneMode == mode) {
        return;
    }
    mUpmixHeadphoneMode = mode;
    updateEffectPriority_l();
}

int EffectDapController::upmixHeadphoneMode() const {
    Mutex::Autolock _l(mLock);
    return mUpmixHeadphoneMode;
}

void EffectDapController::on360RaContents(bool active) {
    Mutex::Autolock _l(mLock);
    if (m360raContents == active) {
        return;
    }
    m360raContents = active;
    ALOGI("%s: 360ra_contents=%d", __func__, active ? 1 : 0);
    updateEffectPriority_l();
}

void EffectDapController::onUpmixPlayingPkg(uid_t uid, const char* packageName) {
    // Phan giai ten package ngoai mLock 1 lan duy nhat thay vi goi 33 lan trong khoa
    std::string pkgStr = (packageName != nullptr) ? packageName : "";
    if (pkgStr.empty() && uid != 0 && uid != static_cast<uid_t>(-1)) {
        pkgStr = resolvePackageNameForUid(uid);
    }
    {
        Mutex::Autolock _l(mLock);
        if (mPlayingPkgUid == uid && mPlayingPkgName == pkgStr) {
            return;
        }
        mPlayingPkgUid = uid;
        mPlayingPkgName = pkgStr;
        if (!pkgStr.empty()) {
            ALOGI("%s: uid=%u pkg=%s", __func__, uid, pkgStr.c_str());
        } else {
            ALOGI("%s: uid=%u", __func__, uid);
        }
    }
    finishUpmixPriorityRefresh(uid, pkgStr);
}

void EffectDapController::onSomcPrioritizedApps(const char* prioritizedApps) {
    std::vector<std::string> next = parseSomcPkgList(prioritizedApps);
    uid_t uid = static_cast<uid_t>(-1);
    std::string pkgName;
    {
        Mutex::Autolock _l(mLock);
        // SE thoat Effect Priority van SetParameters cung list — khong invalidate neu khong doi
        if (next == mPrioritizedApps) {
            return;
        }
        mPrioritizedApps = std::move(next);
        uid = mPlayingPkgUid;
        pkgName = mPlayingPkgName;
        ALOGI("%s: prioritized=%zu playing_pkg=%s", __func__, mPrioritizedApps.size(),
              pkgName.empty() ? "(none)" : pkgName.c_str());
    }
    finishUpmixPriorityRefresh(uid, pkgName);
}

void EffectDapController::onSomcExcludedApps(const char* excludedApps) {
    std::vector<std::string> next = parseSomcPkgList(excludedApps);
    uid_t uid = static_cast<uid_t>(-1);
    std::string pkgName;
    {
        Mutex::Autolock _l(mLock);
        // SE thoat Effect Priority van SetParameters cung list — khong invalidate neu khong doi
        if (next == mExcludedApps) {
            return;
        }
        mExcludedApps = std::move(next);
        uid = mPlayingPkgUid;
        pkgName = mPlayingPkgName;
        ALOGI("%s: excluded=%zu playing_pkg=%s", __func__, mExcludedApps.size(),
              pkgName.empty() ? "(none)" : pkgName.c_str());
    }
    finishUpmixPriorityRefresh(uid, pkgName);
}

void EffectDapController::onSomcAppLists(const char* prioritizedApps, const char* excludedApps) {
    std::vector<std::string> nextPrio = parseSomcPkgList(prioritizedApps);
    std::vector<std::string> nextExcl = parseSomcPkgList(excludedApps);
    uid_t uid = static_cast<uid_t>(-1);
    std::string pkgName;
    {
        Mutex::Autolock _l(mLock);
        const bool prioChanged = (nextPrio != mPrioritizedApps);
        const bool exclChanged = (nextExcl != mExcludedApps);
        if (!prioChanged && !exclChanged) {
            return;
        }
        if (prioChanged) {
            mPrioritizedApps = std::move(nextPrio);
        }
        if (exclChanged) {
            mExcludedApps = std::move(nextExcl);
        }
        uid = mPlayingPkgUid;
        pkgName = mPlayingPkgName;
        ALOGI("%s: prioritized=%zu excluded=%zu playing_pkg=%s", __func__,
              mPrioritizedApps.size(), mExcludedApps.size(),
              pkgName.empty() ? "(none)" : pkgName.c_str());
    }
    finishUpmixPriorityRefresh(uid, pkgName);
}

bool EffectDapController::isMusicListenerEffect(const sp<IAfEffectBase>& effect) {
    return isDlbVolumeListenerEffect(effect);
}

bool EffectDapController::isDlbVolumeListenerEffect(const sp<IAfEffectBase>& effect) {
    if (effect == nullptr) {
        return false;
    }
    static const effect_uuid_t kMusicListenerUuid = {
        0x40f66c8b, 0x5aa5, 0x4345, 0x8919,
        {0x53, 0xec, 0x43, 0x1a, 0xaa, 0x98}};
    // dlb_ring_listener — STREAM_RING: pregain/loudness (khong phai can bang L/R)
    static const effect_uuid_t kRingListenerUuid = {
        0x21d14087, 0x558a, 0x4f21, 0x94a9,
        {0x50, 0x02, 0xdc, 0xe6, 0x4b, 0xce}};
    static const effect_uuid_t kAlarmListenerUuid = {
        0x6aff229c, 0x30c6, 0x4cc8, 0x9957,
        {0xdb, 0xfe, 0x5c, 0x1b, 0xd7, 0xf6}};
    static const effect_uuid_t kNotificationListenerUuid = {
        0x1f0091e3, 0x6ad8, 0x40fe, 0x9b09,
        {0x59, 0x48, 0xf9, 0xa2, 0x6e, 0x7e}};
    const effect_uuid_t& uuid = effect->desc().uuid;
    return memcmp(&uuid, &kMusicListenerUuid, sizeof(effect_uuid_t)) == 0
            || memcmp(&uuid, &kRingListenerUuid, sizeof(effect_uuid_t)) == 0
            || memcmp(&uuid, &kAlarmListenerUuid, sizeof(effect_uuid_t)) == 0
            || memcmp(&uuid, &kNotificationListenerUuid, sizeof(effect_uuid_t)) == 0;
}

bool EffectDapController::requestPregainPrep() {
    const nsecs_t now = systemTime();
    Mutex::Autolock _l(mLock);
    if (mLastPregPrepNs != 0 && (now - mLastPregPrepNs) < kPregPrepMinIntervalNs) {
        return false;
    }
    mLastPregPrepNs = now;
    return true;
}

sp<IAfEffectModule> EffectDapController::globalDapEffect() {
    Mutex::Autolock _l(mLock);
    return mDapEffect;
}

void EffectDapController::executePregainPrep_l(const sp<IAfPlaybackThread>& mlThread) {
    sp<IAfPlaybackThread> dapThread = mDapPlaybackThread.promote();
    if (dapThread == nullptr || mDapEffect == nullptr) {
        return;
    }
    mPendingDapPregPrep = dapThread;
    if (mlThread != nullptr) {
        mPendingMlForResync = mlThread;
    }
    ALOGV("%s() scheduled on mix io=%d", __func__, dapThread->id());
}

void EffectDapController::runPregainPrepSync(const sp<IAfPlaybackThread>& mlThread,
        const sp<IAfPlaybackThread>& dapThread) {
    dapThread->prepareDapPregainForTrackThread(mlThread);
    if (mlThread != nullptr) {
        mlThread->prepareDapPregainResyncVolumes();
        ALOGI("%s() mix io=%d track io=%d", __func__, dapThread->id(), mlThread->id());
    }
}

void EffectDapController::onDapPregPrepComplete_l() {
    sp<IAfPlaybackThread> mlThread = mPendingMlForResync.promote();
    if (mlThread == nullptr) {
        return;
    }
    mPendingMlVolumeResync = mlThread;
    mPendingMlForResync.clear();
}

bool EffectDapController::runPendingDapPregainOnMixThread(
        const sp<IAfPlaybackThread>& mixThread) {
    sp<IAfPlaybackThread> trackThread;
    {
        Mutex::Autolock _l(mLock);
        if (!consumePendingDapPregPrep_l(mixThread)) {
            return false;
        }
        trackThread = mPendingMlForResync.promote();
    }
    mixThread->prepareDapPregainForTrackThread(trackThread);
    Mutex::Autolock _l(mLock);
    onDapPregPrepComplete_l();
    return true;
}

void EffectDapController::preparePregainForMusicListener(
        const sp<IAfPlaybackThread>& mlThread) {
    if (mlThread == nullptr) {
        return;
    }
    sp<IAfPlaybackThread> dapThread;
    {
        Mutex::Autolock _l(mLock);
        dapThread = mDapPlaybackThread.promote();
        if (dapThread == nullptr || mDapEffect == nullptr) {
            mPendingMlPregPrep = mlThread;
            ALOGI("%s() deferred until global DAP bound", __func__);
            return;
        }
    }
    if (!requestPregainPrep()) {
        return;
    }
    runPregainPrepSync(mlThread, dapThread);
}

void EffectDapController::runDeferredPregainPrep() {
    sp<IAfPlaybackThread> mlThread;
    {
        Mutex::Autolock _l(mLock);
        mlThread = mPendingMlPregPrep.promote();
        if (mlThread == nullptr || mDapEffect == nullptr ||
                mDapPlaybackThread.promote() == nullptr) {
            return;
        }
        mPendingMlPregPrep.clear();
    }
    if (!requestPregainPrep()) {
        return;
    }
    ALOGV("%s() running deferred ML preg prep", __func__);
    Mutex::Autolock _l(mLock);
    executePregainPrep_l(mlThread);
}

void EffectDapController::onGlobalMixChainAttached(
        const sp<IAfPlaybackThread>& thread,
        const sp<IAfEffectChain>& chain) {
    if (thread == nullptr || chain == nullptr) {
        return;
    }
    const sp<IAfThreadBase> threadBase = thread;
    {
        Mutex::Autolock _l(mLock);
        mDapPlaybackThread = thread;
        for (size_t i = 0; i < chain->numberOfEffects(); ++i) {
            const sp<IAfEffectModule> effect = chain->getEffectModule(i);
            if (isDapEffect(effect)) {
                mDapEffect = effect;
                ALOGI("%s() global DAP bound to playback thread", __func__);
                break;
            }
        }
    }
    connectDmsIfNeeded(threadBase);
    runDeferredPregainPrep();
}

void EffectDapController::finishDapRestartOnHostThread() {
    Mutex::Autolock _l(mLock);
    finishDapRestartForPregain_l();
}

void EffectDapController::finishDapRestartForPregain_l() {
    if (mDapEffect == nullptr) {
        return;
    }
    // Khong gui SKIP_HARD_BYPASS/SET_BYPASS — libswdap DlbEffectContext khong
    // nhan 0x10005/0x1000a (chi spam "unknown parameter"). Bypass qua HAL.
    char value[PROPERTY_VALUE_MAX] = {};
    property_get(kDolbyEnabledProp, value, "0");
    const bool dolbyOn = mDolbyHalOn || parseDolbyEnabledProp(value);
    if (dolbyOn) {
        setBypass_l(false);
    }
}

bool EffectDapController::consumePendingMlVolumeResync(
        const sp<IAfPlaybackThread>& thread) {
    sp<IAfPlaybackThread> pending;
    {
        Mutex::Autolock _l(mLock);
        pending = mPendingMlVolumeResync.promote();
        if (pending == nullptr || pending.get() != thread.get()) {
            return false;
        }
        mPendingMlVolumeResync.clear();
    }
    ALOGV("%s() ML volume resync on mixer frame", __func__);
    return true;
}

bool EffectDapController::consumePendingDapPregPrep_l(
        const sp<IAfPlaybackThread>& thread) {
    sp<IAfPlaybackThread> pending = mPendingDapPregPrep.promote();
    if (pending == nullptr || pending.get() != thread.get()) {
        return false;
    }
    mPendingDapPregPrep.clear();
    return true;
}

void EffectDapController::effectCreated(const sp<IAfEffectModule>& effect,
                                        const sp<IAfThreadBase>& thread) {
    if (isMusicListenerEffect(effect)) {
        ALOGI("%s() Music Listener attached session %d", __func__, effect->sessionId());
        return;
    }
    if (isUpmixEffect(effect)) {
        Mutex::Autolock _l(mLock);
        mUpmixEffect = effect;
        updateEffectPriority_l();
        ALOGI("%s() 360 Upmix attached session %d mode=%d", __func__, effect->sessionId(),
              mUpmixHeadphoneMode);
        return;
    }
    if (!isDapEffect(effect)) {
        return;
    }
    bool isNew = false;
    {
        Mutex::Autolock _l(mLock);
        isNew = (mDapEffect != effect);
        mDapEffect = effect;
        if (isNew) {
            mBypassed = true;
        }
        if (thread != nullptr && effect->sessionId() == AUDIO_SESSION_OUTPUT_MIX) {
            mDapPlaybackThread = thread->asIAfPlaybackThread();
        }
    }
    ALOGI("%s() DAP effect %s %p session=%d", __func__, isNew ? "created" : "reattached",
            effect.get(), effect->sessionId());
    connectDmsIfNeeded(thread);
    const bool isGlobalDap = effect->sessionId() == AUDIO_SESSION_OUTPUT_MIX;
    {
        Mutex::Autolock _l(mLock);
        updateBypassFromProperty_l();
    }
    if (isGlobalDap) {
        runDeferredPregainPrep();
    }
}

void EffectDapController::effectReleased(const sp<IAfEffectModule>& effect) {
    if (isUpmixEffect(effect)) {
        Mutex::Autolock _l(mLock);
        if (mUpmixEffect == effect) {
            mUpmixEffect.clear();
        }
        ALOGD("%s() 360 Upmix released %p", __func__, effect.get());
        return;
    }
    if (!isDapEffect(effect)) {
        return;
    }
    bool shouldDisconnect = false;
    {
        Mutex::Autolock _l(mLock);
        if (mDapEffect == effect) {
            mDapEffect.clear();
            mDapPlaybackThread.clear();
            mBypassed = true;
            shouldDisconnect = (mDmsClient != nullptr);
        }
    }
    // Ngat ket noi DMS ngoai mLock de tranh deadlock voi HIDL callback
    if (shouldDisconnect) {
        mDmsClient->disconnect();
    }
    ALOGD("%s() DAP effect released %p", __func__, effect.get());
}

void EffectDapController::effectSuspended(const sp<IAfEffectBase>& effect, bool suspended) {
    if (!isDapEffect(effect)) {
        return;
    }
    ALOGD("%s() DAP effect suspended=%d", __func__, suspended);
    if (!suspended) {
        Mutex::Autolock _l(mLock);
        if (!mBypassed) {
            setBypass_l(false);
        }
    }
}

void EffectDapController::updateBypassFromProperty() {
    bool shouldInvalidate = false;
    {
        Mutex::Autolock _l(mLock);
        updateBypassFromProperty_l();
        shouldInvalidate = consumeInvalidateAfterUnlock_l();
    }
    runAfterRoutingUpdate(shouldInvalidate);
}

void EffectDapController::updateBypassFromDolbyHalState(bool dolbyOn) {
    bool shouldInvalidate = false;
    {
        Mutex::Autolock _l(mLock);
        const bool halChanged = (mDolbyHalOn != dolbyOn);
        mDolbyHalStateKnown = true;
        mDolbyHalOn = dolbyOn;
        if (halChanged) {
            ALOGI("%s() hal dolby=%d", __func__, dolbyOn ? 1 : 0);
        }
        updateBypassFromProperty_l();
        shouldInvalidate = consumeInvalidateAfterUnlock_l();
    }
    runAfterRoutingUpdate(shouldInvalidate);
}

void EffectDapController::updateBypassFromDseeHalState(bool dseeOn) {
    bool finishDap = false;
    bool shouldInvalidate = false;
    {
        Mutex::Autolock _l(mLock);
        const bool halChanged = (mDseeHalOn != dseeOn);
        mDseeHalOn = dseeOn;
        if (halChanged) {
            ALOGI("%s() hal dsee=%d", __func__, dseeOn ? 1 : 0);
        }
        char value[PROPERTY_VALUE_MAX] = {};
        property_get(kDolbyEnabledProp, value, "0");
        const bool dolbyOn = mDolbyHalOn || parseDolbyEnabledProp(value);
        if (halChanged && dolbyOn) {
            // Routing stays on deep_buffer but PAL may latch DSEE on the open stream.
            mInvalidateMusicAfterUnlock = true;
            finishDap = true;
        }
        updateBypassFromProperty_l();
        shouldInvalidate = consumeInvalidateAfterUnlock_l();
    }
    const int dseeSleepUs = dseeOn
            ? property_get_int32("vendor.audio.invalidate_sleep_dsee_on", 50000)
            : property_get_int32("vendor.audio.invalidate_sleep_dsee_off", 120000);
    runAfterRoutingUpdate(shouldInvalidate, dseeSleepUs);
    if (finishDap) {
        Mutex::Autolock _l(mLock);
        finishDapRestartForPregain_l();
    }
}

void EffectDapController::finishRoutingUpdate_l(bool dolbyOn) {
    const bool dseeRoute = mDseeHalOn && (!dolbyOn || mUpmixSupportedPkg);
    const bool dolbyMixerRoute = dolbyOn && !dseeRoute;
    if (!mEffectiveRoutingInitialized) {
        mEffectiveDolbyRoute = dolbyMixerRoute;
        mEffectiveDseeRoute = dseeRoute;
        mEffectiveRoutingInitialized = true;
        return;
    }
    if (mEffectiveDseeRoute != dseeRoute) {
        ALOGI("%s() dsee route changed %d->%d (dolby %d->%d), invalidate music",
              __func__, mEffectiveDseeRoute ? 1 : 0, dseeRoute ? 1 : 0,
              mEffectiveDolbyRoute ? 1 : 0, dolbyMixerRoute ? 1 : 0);
        mEffectiveDseeRoute = dseeRoute;
        mEffectiveDolbyRoute = dolbyMixerRoute;
        mInvalidateMusicAfterUnlock = true;
        return;
    }
    // Dolby mixer on/off stays on deep_buffer — stock does not invalidate for that alone.
    mEffectiveDolbyRoute = dolbyMixerRoute;
}

bool EffectDapController::consumeInvalidateAfterUnlock_l() {
    const bool shouldInvalidate = mInvalidateMusicAfterUnlock;
    mInvalidateMusicAfterUnlock = false;
    return shouldInvalidate;
}

void EffectDapController::runAfterRoutingUpdate(bool shouldInvalidate, int sleepBeforeUsOverride) {
    if (!shouldInvalidate) {
        return;
    }
    if (mAudioFlinger != nullptr) {
        // Su dung scheduleSonyMusicRoutingInvalidate voi khoang dem em ai de tranh cat ngang buffer audio gay pop
        const int sleepUs = sleepBeforeUsOverride >= 0
                ? sleepBeforeUsOverride
                : property_get_int32("vendor.audio.invalidate_sleep_before", 100000);
        scheduleSonyMusicRoutingInvalidate(mAudioFlinger, false, sleepUs);
    }
}

void EffectDapController::applyBypassState_l(bool dolbyOn) {
    const bool bypass = !dolbyOn;
    const bool changed = mBypassed != bypass;
    mBypassed = bypass;
    if (changed) {
        ALOGI("%s() dolby_on=%d bypass=%d", __func__, dolbyOn ? 1 : 0, bypass ? 1 : 0);
    }
    // Chi cap nhat mBypassed — khong gui SET_BYPASS/SKIP_HARD_BYPASS xuong DAP
    // blob (unknown param 65541/65546). Tuning Dolby-off do dle_ds_state/HAL.
}

void EffectDapController::updateBypassFromProperty_l() {
    char value[PROPERTY_VALUE_MAX] = {};
    property_get(kDolbyEnabledProp, value, "0");
    const bool dolbyOn = mDolbyHalOn || parseDolbyEnabledProp(value);
    applyBypassState_l(dolbyOn);
    updateEffectPriority_l();
    finishRoutingUpdate_l(dolbyOn);
}

status_t EffectDapController::setBypass_l(bool bypass) {
    // No-op: EFFECT_PARAM_SET_BYPASS (0x10005) / SKIP_HARD_BYPASS (0x1000a)
    // khong duoc DlbEffectContext/libswdap xu ly — gui chi tao log E.
    // Trang thai bypass da nam o mBypassed + HAL dle_ds_state.
    (void)bypass;
    if (mDapEffect == nullptr) {
        return NO_INIT;
    }
    return NO_ERROR;
}

void EffectDapController::connectDmsIfNeeded(const sp<IAfThreadBase>& thread) {
    if (mDmsClient == nullptr) {
        return;
    }
    sp<IAfEffectModule> effect;
    {
        Mutex::Autolock _l(mLock);
        effect = mDapEffect;
    }
    if (effect == nullptr) {
        return;
    }
    const audio_session_t sessionId = effect->sessionId();
    audio_io_handle_t ioHandle = AUDIO_IO_HANDLE_NONE;
    if (thread != nullptr) {
        ioHandle = thread->id();
    }
    if (ioHandle == AUDIO_IO_HANDLE_NONE) {
        return;
    }
    const status_t status = mDmsClient->connect(sessionId, ioHandle);
    if (status != NO_ERROR) {
        ALOGW("%s() DMS connect failed: %d", __func__, status);
    }
}

void EffectDapController::applyDapParamUpdate_l(const std::vector<uint8_t>& params) {
    // Stock Sony audioserver does not relay DMS blobs through EFFECT_CMD_SET_PARAM.
    (void)params;
}

} // namespace android
