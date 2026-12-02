/*
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "EffectDapDmsClient"

#include "EffectDapDmsClient.h"

#include "ds_config.h"

#include <android/hidl/base/1.0/IBase.h>
#include <hidl/HidlSupport.h>
#include <hidl/HidlTransportSupport.h>
#include <utils/Log.h>
#include <vendor/dolby/hardware/dms/2.0/IDms.h>
#include <vendor/dolby/hardware/dms/2.0/IDmsCallbacks.h>

#include <mutex>

namespace android {

using ::android::hardware::hidl_death_recipient;
using ::android::hardware::hidl_vec;
using ::android::hardware::Return;
using ::android::hardware::Void;
using ::vendor::dolby::hardware::dms::V2_0::IDms;
using ::vendor::dolby::hardware::dms::V2_0::IDmsCallbacks;

namespace {

const char* kDmsServiceName = "default";

const char* dolbyEffectOnLabel(int64_t value) {
    return value != 0 ? "on" : "off";
}

} // namespace

// Cong dong bo de callback HIDL khong truy cap vao con tro EffectDapDmsClient da bi huy
struct EffectDapDmsClient::CallbackGate {
    std::mutex lock;
    EffectDapDmsClient* owner = nullptr;
};

struct EffectDapDmsClient::HidlState {
    class Callbacks : public IDmsCallbacks {
    public:
        explicit Callbacks(std::shared_ptr<CallbackGate> gate) : mGate(std::move(gate)) {}

        Return<void> onDapParamUpdate(const hidl_vec<uint8_t>& params) override {
            if (mGate == nullptr) {
                return Void();
            }
            std::vector<uint8_t> copy(params.begin(), params.end());
            std::lock_guard<std::mutex> gateLock(mGate->lock);
            if (mGate->owner != nullptr) {
                mGate->owner->onDapParamUpdate(copy);
            }
            return Void();
        }

    private:
        std::shared_ptr<CallbackGate> mGate;
    };

    class ServiceDeathRecipient : public hidl_death_recipient {
    public:
        explicit ServiceDeathRecipient(std::shared_ptr<CallbackGate> gate)
            : mGate(std::move(gate)) {}

        void serviceDied(uint64_t /*cookie*/,
                const wp<::android::hidl::base::V1_0::IBase>& /*who*/) override {
            ALOGW("%s() DMS service died", __func__);
            if (mGate == nullptr) {
                return;
            }
            std::lock_guard<std::mutex> gateLock(mGate->lock);
            if (mGate->owner != nullptr) {
                mGate->owner->onServiceDied();
            }
        }

    private:
        std::shared_ptr<CallbackGate> mGate;
    };

    sp<IDms> service;
    sp<Callbacks> callbacks;
    sp<ServiceDeathRecipient> deathRecipient;
};

EffectDapDmsClient::EffectDapDmsClient() : mGate(std::make_shared<CallbackGate>()) {
    mGate->owner = this;
}

EffectDapDmsClient::~EffectDapDmsClient() {
    if (mGate != nullptr) {
        std::lock_guard<std::mutex> gateLock(mGate->lock);
        mGate->owner = nullptr;
    }
    disconnect();
}

void EffectDapDmsClient::setCallbacks(ParamUpdateFn onParamUpdate, DolbyStateFn onDolbyState) {
    Mutex::Autolock _l(mLock);
    mOnParamUpdate = std::move(onParamUpdate);
    mOnDolbyState = std::move(onDolbyState);
}

status_t EffectDapDmsClient::connect(audio_session_t sessionId, audio_io_handle_t ioHandle) {
    sp<IDms> oldService;
    sp<HidlState::Callbacks> oldCallbacks;
    sp<HidlState::ServiceDeathRecipient> oldDeathRecipient;
    audio_session_t oldSessionId = AUDIO_SESSION_NONE;
    audio_io_handle_t oldIoHandle = AUDIO_IO_HANDLE_NONE;
    bool needUnregister = false;

    sp<IDms> newService;
    sp<HidlState::Callbacks> callbacks;
    sp<HidlState::ServiceDeathRecipient> deathRecipient;

    {
        Mutex::Autolock _l(mLock);
        if (mRegistered && mSessionId == sessionId && mIoHandle == ioHandle) {
            return NO_ERROR;
        }
        if (mRegistered && mHidl != nullptr) {
            oldService = mHidl->service;
            oldCallbacks = mHidl->callbacks;
            oldDeathRecipient = mHidl->deathRecipient;
            oldSessionId = mSessionId;
            oldIoHandle = mIoHandle;
            needUnregister = (oldService != nullptr && oldCallbacks != nullptr);
            mRegistered = false;
            mSessionId = AUDIO_SESSION_NONE;
            mIoHandle = AUDIO_IO_HANDLE_NONE;
        }
        if (mHidl == nullptr) {
            mHidl = std::make_unique<HidlState>();
            mHidl->callbacks = new HidlState::Callbacks(mGate);
            mHidl->deathRecipient = new HidlState::ServiceDeathRecipient(mGate);
        }
        callbacks = mHidl->callbacks;
        deathRecipient = mHidl->deathRecipient;
    }

    // Thuc hien HIDL unregister ngoai mLock de tranh deadlock AB-BA voi binder callback
    if (needUnregister) {
        oldService->unregisterClient(oldCallbacks, static_cast<int32_t>(oldSessionId),
                static_cast<int32_t>(oldIoHandle));
        if (oldDeathRecipient != nullptr) {
            oldService->unlinkToDeath(oldDeathRecipient);
        }
    }

    newService = IDms::tryGetService(kDmsServiceName);
    if (newService == nullptr) {
        ALOGW("%s Cannot get Dolby manager service.", __func__);
        return NO_INIT;
    }

    Return<bool> linkStatus = newService->linkToDeath(deathRecipient, 0);
    ALOGI("registerClient() linkToDeath = %d", linkStatus.isOk() && linkStatus ? 1 : 0);

    Return<void> regStatus = newService->registerClient(callbacks, static_cast<int32_t>(sessionId),
            static_cast<int32_t>(ioHandle));
    if (!regStatus.isOk()) {
        ALOGW("%s() registerClient failed: %s", __func__, regStatus.description().c_str());
        if (deathRecipient != nullptr) {
            newService->unlinkToDeath(deathRecipient);
        }
        return DEAD_OBJECT;
    }

    {
        Mutex::Autolock _l(mLock);
        if (mHidl == nullptr) {
            mHidl = std::make_unique<HidlState>();
            mHidl->callbacks = callbacks;
            mHidl->deathRecipient = deathRecipient;
        }
        mHidl->service = newService;
        mSessionId = sessionId;
        mIoHandle = ioHandle;
        mRegistered = true;
    }
    ALOGI("%s() registered session=%d io=%d", __func__, sessionId, ioHandle);
    refreshCachedState();
    return NO_ERROR;
}

void EffectDapDmsClient::disconnect() {
    sp<IDms> service;
    sp<HidlState::Callbacks> callbacks;
    sp<HidlState::ServiceDeathRecipient> deathRecipient;
    audio_session_t sessionId = AUDIO_SESSION_NONE;
    audio_io_handle_t ioHandle = AUDIO_IO_HANDLE_NONE;
    bool needUnregister = false;

    {
        Mutex::Autolock _l(mLock);
        if (mRegistered && mHidl != nullptr && mHidl->service != nullptr &&
                mHidl->callbacks != nullptr) {
            service = mHidl->service;
            callbacks = mHidl->callbacks;
            deathRecipient = mHidl->deathRecipient;
            sessionId = mSessionId;
            ioHandle = mIoHandle;
            needUnregister = true;
        }
        mRegistered = false;
        mSessionId = AUDIO_SESSION_NONE;
        mIoHandle = AUDIO_IO_HANDLE_NONE;
    }

    // Goi HIDL ngoai mLock de callback tu DMS khong bi treo chong cheo
    if (needUnregister) {
        service->unregisterClient(callbacks, static_cast<int32_t>(sessionId),
                static_cast<int32_t>(ioHandle));
        if (deathRecipient != nullptr) {
            service->unlinkToDeath(deathRecipient);
        }
    }
}

void EffectDapDmsClient::refreshCachedState() {
    sp<IDms> service;
    DolbyStateFn stateCb;
    {
        Mutex::Autolock _l(mLock);
        if (mHidl == nullptr || mHidl->service == nullptr) {
            return;
        }
        service = mHidl->service;
        stateCb = mOnDolbyState;
    }

    // Truy van HIDL va goi stateCb hoan toan ngoai mLock
    auto query = [&](int32_t paramId, const char* label) {
        auto result = service->getIntParam(paramId);
        if (!result.isOk()) {
            ALOGW("%s() getIntParam(%d) failed: %s", __func__, paramId,
                    result.description().c_str());
            return;
        }
        const int64_t value = result;
        ALOGI("  %s status cached: %s", label, dolbyEffectOnLabel(value));
        if (paramId == DMS_INT_PARAM_DOLBY_EFFECT_ON && stateCb) {
            stateCb(value != 0);
        }
    };

    query(DMS_INT_PARAM_DOLBY_EFFECT_ON, "DolbyEffect On");
    query(DMS_INT_PARAM_DOLBY_CONTENTS, "Dolby Contents");
    query(DMS_INT_PARAM_DOLBY_PRIORITIZED, "Dolby Prioritized");
}

void EffectDapDmsClient::onDapParamUpdate(const std::vector<uint8_t>& params) {
    ParamUpdateFn cb;
    {
        Mutex::Autolock _l(mLock);
        cb = mOnParamUpdate;
    }
    if (cb) {
        cb(params);
    }
}

void EffectDapDmsClient::onServiceDied() {
    Mutex::Autolock _l(mLock);
    if (mHidl != nullptr) {
        mHidl->service.clear();
    }
    mRegistered = false;
    mSessionId = AUDIO_SESSION_NONE;
    mIoHandle = AUDIO_IO_HANDLE_NONE;
}

} // namespace android
