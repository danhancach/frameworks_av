/*
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "EffectDapDmsClient"

#include "EffectDapDmsClient.h"

#include "ds_config.h"

#include <android/binder_auto_utils.h>
#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_parcel.h>
#include <android/binder_stability.h>
#include <android/binder_status.h>
#include <utils/Log.h>

#include <cstring>
#include <mutex>

namespace android {

namespace {

constexpr const char* kDmsServiceInstance = "vendor.dolby.dms.IDms/default";
constexpr const char* kDmsDescriptor = "vendor.dolby.dms.IDms";
constexpr const char* kDmsCallbacksDescriptor = "vendor.dolby.dms.IDmsCallbacks";

// Ma transaction xac minh tu vendor/dolby/dms/IDms$Stub$Proxy.smali va IDmsCallbacks$Stub.smali
constexpr transaction_code_t kTxHandleRequest = 2;
constexpr transaction_code_t kTxRegisterCallback = 3;
constexpr transaction_code_t kTxUnregisterCallback = 4;
constexpr transaction_code_t kTxCbOnEvent = 1;
constexpr transaction_code_t kTxCbHandleEvent = 2;

// Hang so protocol xac minh tu DmsHalAidl.smali
constexpr int32_t kDmsCmdGetIntParams = 0x47494e54;   // 'GINT'
constexpr int32_t kDmsCallbackDapUpdate = 0x43445544; // 'CDUD'

const char* dolbyEffectOnLabel(int64_t value) {
    return value != 0 ? "on" : "off";
}

bool vecByteAllocator(void* arrayData, int32_t length, int8_t** outBuffer) {
    auto* vec = static_cast<std::vector<uint8_t>*>(arrayData);
    if (vec == nullptr || length < 0) {
        return false;
    }
    vec->resize(static_cast<size_t>(length));
    *outBuffer = length > 0 ? reinterpret_cast<int8_t*>(vec->data()) : nullptr;
    return true;
}

// Dong goi cookie 8 byte (ioHandle, sessionId) giong Parcel.writeInt cua DmsHalAidl
std::vector<uint8_t> makeClientCookie(audio_session_t sessionId, audio_io_handle_t ioHandle) {
    std::vector<uint8_t> cookie(8);
    const int32_t io = static_cast<int32_t>(ioHandle);
    const int32_t session = static_cast<int32_t>(sessionId);
    std::memcpy(cookie.data(), &io, sizeof(io));
    std::memcpy(cookie.data() + sizeof(io), &session, sizeof(session));
    return cookie;
}

// Dong goi payload 8 byte (count=1, paramId) giong Parcel.writeIntArray
std::vector<uint8_t> makeGetIntParamRequest(int32_t paramId) {
    std::vector<uint8_t> req(8);
    const int32_t count = 1;
    std::memcpy(req.data(), &count, sizeof(count));
    std::memcpy(req.data() + sizeof(count), &paramId, sizeof(paramId));
    return req;
}

// Giai ma payload 12 byte (count>=1, int64 value) giong Parcel.readLongArray
bool parseGetIntParamResponse(const std::vector<uint8_t>& resp, int64_t* outValue) {
    if (outValue == nullptr || resp.size() < 12) {
        return false;
    }
    int32_t count = 0;
    std::memcpy(&count, resp.data(), sizeof(count));
    if (count < 1) {
        return false;
    }
    std::memcpy(outValue, resp.data() + sizeof(count), sizeof(*outValue));
    return true;
}

void* dummyCreate(void* /*args*/) { return nullptr; }
void dummyDestroy(void* /*userData*/) {}
binder_status_t dummyOnTransact(AIBinder* /*binder*/, transaction_code_t /*code*/,
                                const AParcel* /*in*/, AParcel* /*out*/) {
    return STATUS_UNKNOWN_TRANSACTION;
}

const AIBinder_Class* getDmsClientClass() {
    static const AIBinder_Class* sClass = AIBinder_Class_define(
            kDmsDescriptor, dummyCreate, dummyDestroy, dummyOnTransact);
    return sClass;
}

} // namespace

// Cong dong bo de callback/death binder khong truy cap vao EffectDapDmsClient da bi huy
struct EffectDapDmsClient::CallbackGate {
    std::mutex lock;
    EffectDapDmsClient* owner = nullptr;
};

struct EffectDapDmsClient::BinderState {
    static void* cbOnCreate(void* args) {
        auto* gate = static_cast<std::shared_ptr<CallbackGate>*>(args);
        return new std::shared_ptr<CallbackGate>(*gate);
    }

    static void cbOnDestroy(void* userData) {
        delete static_cast<std::shared_ptr<CallbackGate>*>(userData);
    }

    static binder_status_t cbOnTransact(AIBinder* binder, transaction_code_t code,
                                        const AParcel* in, AParcel* out) {
        if (code == kTxCbOnEvent) {
            int32_t event = 0;
            std::vector<uint8_t> data;
            if (AParcel_readInt32(in, &event) != STATUS_OK ||
                AParcel_readByteArray(in, &data, vecByteAllocator) != STATUS_OK) {
                return STATUS_BAD_VALUE;
            }
            if (event == kDmsCallbackDapUpdate) {
                auto* gatePtr = static_cast<std::shared_ptr<CallbackGate>*>(
                        AIBinder_getUserData(binder));
                if (gatePtr != nullptr && *gatePtr != nullptr) {
                    std::lock_guard<std::mutex> gateLock((*gatePtr)->lock);
                    if ((*gatePtr)->owner != nullptr) {
                        (*gatePtr)->owner->onDapParamUpdate(data);
                    }
                }
            }
            return STATUS_OK;
        }
        if (code == kTxCbHandleEvent) {
            int32_t event = 0;
            std::vector<uint8_t> data;
            if (AParcel_readInt32(in, &event) != STATUS_OK ||
                AParcel_readByteArray(in, &data, vecByteAllocator) != STATUS_OK) {
                return STATUS_BAD_VALUE;
            }
            AStatus* ok = AStatus_newOk();
            const binder_status_t st = AParcel_writeStatusHeader(out, ok);
            AStatus_delete(ok);
            if (st != STATUS_OK) {
                return st;
            }
            return AParcel_writeByteArray(out, nullptr, 0);
        }
        return STATUS_UNKNOWN_TRANSACTION;
    }

    static const AIBinder_Class* getCallbacksClass() {
        static const AIBinder_Class* sClass = AIBinder_Class_define(
                kDmsCallbacksDescriptor, cbOnCreate, cbOnDestroy, cbOnTransact);
        return sClass;
    }

    static void onBinderDied(void* cookie) {
        ALOGW("%s() DMS service died", __func__);
        auto* gatePtr = static_cast<std::shared_ptr<CallbackGate>*>(cookie);
        if (gatePtr == nullptr || *gatePtr == nullptr) {
            return;
        }
        std::lock_guard<std::mutex> gateLock((*gatePtr)->lock);
        if ((*gatePtr)->owner != nullptr) {
            (*gatePtr)->owner->onServiceDied();
        }
    }

    static void onBinderUnlinked(void* cookie) {
        delete static_cast<std::shared_ptr<CallbackGate>*>(cookie);
    }

    ndk::SpAIBinder service;
    ndk::SpAIBinder callbacks;
    ndk::ScopedAIBinder_DeathRecipient deathRecipient;
    std::shared_ptr<CallbackGate>* deathCookie = nullptr;
};

namespace {

binder_status_t callRegisterCallback(AIBinder* service, transaction_code_t code,
                                     AIBinder* cbBinder, const std::vector<uint8_t>& cookie) {
    AParcel* in = nullptr;
    AParcel* out = nullptr;
    binder_status_t st = AIBinder_prepareTransaction(service, &in);
    if (st != STATUS_OK) {
        return st;
    }
    st = AParcel_writeInt32(in, kDmsCallbackDapUpdate);
    if (st == STATUS_OK) {
        st = AParcel_writeStrongBinder(in, cbBinder);
    }
    if (st == STATUS_OK) {
        st = AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(cookie.data()),
                                    static_cast<int32_t>(cookie.size()));
    }
    if (st != STATUS_OK) {
        AParcel_delete(in);
        return st;
    }
    st = AIBinder_transact(service, code, &in, &out, 0);
    if (st == STATUS_OK && out != nullptr) {
        AStatus* replyStatus = nullptr;
        st = AParcel_readStatusHeader(out, &replyStatus);
        if (st == STATUS_OK && replyStatus != nullptr) {
            if (!AStatus_isOk(replyStatus)) {
                st = AStatus_getStatus(replyStatus);
            }
            AStatus_delete(replyStatus);
        }
    }
    if (out != nullptr) {
        AParcel_delete(out);
    }
    return st;
}

binder_status_t callHandleRequest(AIBinder* service, int32_t cmd,
                                  const std::vector<uint8_t>& req,
                                  std::vector<uint8_t>* resp) {
    AParcel* in = nullptr;
    AParcel* out = nullptr;
    binder_status_t st = AIBinder_prepareTransaction(service, &in);
    if (st != STATUS_OK) {
        return st;
    }
    st = AParcel_writeInt32(in, cmd);
    if (st == STATUS_OK) {
        st = AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(req.data()),
                                    static_cast<int32_t>(req.size()));
    }
    if (st != STATUS_OK) {
        AParcel_delete(in);
        return st;
    }
    st = AIBinder_transact(service, kTxHandleRequest, &in, &out, 0);
    if (st == STATUS_OK && out != nullptr) {
        AStatus* replyStatus = nullptr;
        st = AParcel_readStatusHeader(out, &replyStatus);
        if (st == STATUS_OK && replyStatus != nullptr) {
            if (!AStatus_isOk(replyStatus)) {
                st = AStatus_getStatus(replyStatus);
            } else if (resp != nullptr) {
                st = AParcel_readByteArray(out, resp, vecByteAllocator);
            }
            AStatus_delete(replyStatus);
        }
    }
    if (out != nullptr) {
        AParcel_delete(out);
    }
    return st;
}

} // namespace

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
    ndk::SpAIBinder oldService;
    ndk::SpAIBinder oldCallbacks;
    AIBinder_DeathRecipient* oldDeath = nullptr;
    std::shared_ptr<CallbackGate>* oldDeathCookie = nullptr;
    audio_session_t oldSessionId = AUDIO_SESSION_NONE;
    audio_io_handle_t oldIoHandle = AUDIO_IO_HANDLE_NONE;
    bool needUnregister = false;

    {
        Mutex::Autolock _l(mLock);
        if (mRegistered && mSessionId == sessionId && mIoHandle == ioHandle) {
            return NO_ERROR;
        }
        if (mRegistered && mState != nullptr) {
            oldService = mState->service;
            oldCallbacks = mState->callbacks;
            oldDeath = mState->deathRecipient.get();
            oldDeathCookie = mState->deathCookie;
            mState->deathCookie = nullptr;
            oldSessionId = mSessionId;
            oldIoHandle = mIoHandle;
            needUnregister = (oldService.get() != nullptr && oldCallbacks.get() != nullptr);
            mRegistered = false;
            mSessionId = AUDIO_SESSION_NONE;
            mIoHandle = AUDIO_IO_HANDLE_NONE;
        }
    }

    if (needUnregister) {
        callRegisterCallback(oldService.get(), kTxUnregisterCallback, oldCallbacks.get(),
                             makeClientCookie(oldSessionId, oldIoHandle));
        if (oldDeath != nullptr) {
            AIBinder_unlinkToDeath(oldService.get(), oldDeath, oldDeathCookie);
        }
    }

    // Dung checkService (non-blocking) tuong duong tryGetService cu, tranh treo boot
    ndk::SpAIBinder newService(AServiceManager_checkService(kDmsServiceInstance));
    if (newService.get() == nullptr ||
        !AIBinder_associateClass(newService.get(), getDmsClientClass())) {
        ALOGW("%s Cannot get Dolby manager service.", __func__);
        return NO_INIT;
    }

    std::shared_ptr<CallbackGate> gateCopy = mGate;
    ndk::SpAIBinder cbBinder(AIBinder_new(BinderState::getCallbacksClass(), &gateCopy));
    if (cbBinder.get() == nullptr) {
        ALOGW("%s() cannot create callback binder", __func__);
        return NO_INIT;
    }
    AIBinder_markVintfStability(cbBinder.get());

    AIBinder_DeathRecipient* rawDeath = AIBinder_DeathRecipient_new(&BinderState::onBinderDied);
    AIBinder_DeathRecipient_setOnUnlinked(rawDeath, &BinderState::onBinderUnlinked);
    ndk::ScopedAIBinder_DeathRecipient deathRecipient(rawDeath);
    auto* deathCookie = new std::shared_ptr<CallbackGate>(mGate);

    const binder_status_t linkRc = AIBinder_linkToDeath(
            newService.get(), deathRecipient.get(), deathCookie);
    ALOGI("registerClient() linkToDeath = %d", linkRc == STATUS_OK ? 1 : 0);
    if (linkRc != STATUS_OK) {
        delete deathCookie;
        deathCookie = nullptr;
    }

    const binder_status_t regRc = callRegisterCallback(
            newService.get(), kTxRegisterCallback, cbBinder.get(),
            makeClientCookie(sessionId, ioHandle));
    if (regRc != STATUS_OK) {
        ALOGW("%s() registerCallback failed: %d", __func__, regRc);
        if (deathCookie != nullptr) {
            AIBinder_unlinkToDeath(newService.get(), deathRecipient.get(), deathCookie);
        }
        return DEAD_OBJECT;
    }

    {
        Mutex::Autolock _l(mLock);
        if (mState == nullptr) {
            mState = std::make_unique<BinderState>();
        }
        mState->service = std::move(newService);
        mState->callbacks = std::move(cbBinder);
        mState->deathRecipient = std::move(deathRecipient);
        mState->deathCookie = deathCookie;
        mSessionId = sessionId;
        mIoHandle = ioHandle;
        mRegistered = true;
    }
    ALOGI("%s() registered session=%d io=%d", __func__, sessionId, ioHandle);
    refreshCachedState();
    return NO_ERROR;
}

void EffectDapDmsClient::disconnect() {
    ndk::SpAIBinder service;
    ndk::SpAIBinder callbacks;
    ndk::ScopedAIBinder_DeathRecipient deathRecipient;
    std::shared_ptr<CallbackGate>* deathCookie = nullptr;
    audio_session_t sessionId = AUDIO_SESSION_NONE;
    audio_io_handle_t ioHandle = AUDIO_IO_HANDLE_NONE;
    bool needUnregister = false;

    {
        Mutex::Autolock _l(mLock);
        if (mRegistered && mState != nullptr && mState->service.get() != nullptr &&
                mState->callbacks.get() != nullptr) {
            service = mState->service;
            callbacks = mState->callbacks;
            deathRecipient = std::move(mState->deathRecipient);
            deathCookie = mState->deathCookie;
            mState->deathCookie = nullptr;
            sessionId = mSessionId;
            ioHandle = mIoHandle;
            needUnregister = true;
        }
        mRegistered = false;
        mSessionId = AUDIO_SESSION_NONE;
        mIoHandle = AUDIO_IO_HANDLE_NONE;
    }

    if (needUnregister) {
        callRegisterCallback(service.get(), kTxUnregisterCallback, callbacks.get(),
                             makeClientCookie(sessionId, ioHandle));
        if (deathRecipient.get() != nullptr) {
            AIBinder_unlinkToDeath(service.get(), deathRecipient.get(), deathCookie);
        }
    }
}

void EffectDapDmsClient::refreshCachedState() {
    ndk::SpAIBinder service;
    DolbyStateFn stateCb;
    {
        Mutex::Autolock _l(mLock);
        if (mState == nullptr || mState->service.get() == nullptr) {
            return;
        }
        service = mState->service;
        stateCb = mOnDolbyState;
    }

    auto query = [&](int32_t paramId, const char* label) {
        std::vector<uint8_t> resp;
        const binder_status_t st = callHandleRequest(
                service.get(), kDmsCmdGetIntParams, makeGetIntParamRequest(paramId), &resp);
        if (st != STATUS_OK) {
            ALOGW("%s() getIntParam(%d) failed: %d", __func__, paramId, st);
            return;
        }
        int64_t value = 0;
        if (!parseGetIntParamResponse(resp, &value)) {
            ALOGW("%s() getIntParam(%d) invalid resp size=%zu", __func__, paramId, resp.size());
            return;
        }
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
    if (mState != nullptr) {
        mState->service.set(nullptr);
        mState->callbacks.set(nullptr);
        // wsr-debt: ceiling=ro ri 1 cap phat cookie neu DMS service chet giua phien; upgrade=giu cookie trong BinderState thay vi cap phat dong
        mState->deathCookie = nullptr;
    }
    mRegistered = false;
    mSessionId = AUDIO_SESSION_NONE;
    mIoHandle = AUDIO_IO_HANDLE_NONE;
}

} // namespace android
