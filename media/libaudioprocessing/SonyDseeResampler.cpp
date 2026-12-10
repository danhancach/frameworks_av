#define LOG_TAG "SonyDseeResampler"

#include <dlfcn.h>
#include <mutex>

#include <log/log.h>
#include <media/AudioResampler.h>

namespace android {

namespace {

constexpr const char* kDseeResamplerLib = "libsonydseeaudioresampler.so";

// Toan bo DSP nam trong blob; lop nay chi chuyen tiep ABI
using CreateFn = void* (*)(audio_format_t, int, int, int);
using InitFn = void (*)(void*);
using SetSampleRateFn = void (*)(void*, int32_t);
using SetVolumeFn = void (*)(void*, float, float);
using ResampleFn = size_t (*)(void*, int32_t*, size_t, AudioBufferProvider*);
using ResetFn = void (*)(void*);
using SetParameterFn = void (*)(void*, int, int);
using DestroyFn = void (*)(void*);

struct DseeApi {
    // _ZN7android14AudioResampler6createE14audio_format_tiiNS0_11src_qualityE
    CreateFn create = nullptr;
    // _ZN7android18AudioResamplerDSEE4initEv
    InitFn init = nullptr;
    // _ZN7android18AudioResamplerDSEE13setSampleRateEi
    SetSampleRateFn setSampleRate = nullptr;
    // _ZN7android18AudioResamplerDSEE9setVolumeEff
    SetVolumeFn setVolume = nullptr;
    // _ZN7android18AudioResamplerDSEE8resampleEPimPNS_19AudioBufferProviderE
    ResampleFn resample = nullptr;
    // _ZN7android18AudioResamplerDSEE5resetEv
    ResetFn reset = nullptr;
    // _ZN7android18AudioResamplerDSEE12setParameterEii
    SetParameterFn setParameter = nullptr;
    // _ZN7android18AudioResamplerDSEED0Ev (deleting dtor, blob tu tru currentMHz)
    DestroyFn destroy = nullptr;
    // _ZTVN7android18AudioResamplerDSEEE + 16 (bo offset-to-top va typeinfo)
    void** vtable = nullptr;
};

DseeApi gApi;
std::once_flag gLoadOnce;

bool resolveSym(void* handle, const char* name, void** out) {
    void* sym = dlsym(handle, name);
    if (sym == nullptr) {
        ALOGE("dlsym(%s) that bai: %s", name, dlerror());
        return false;
    }
    *out = sym;
    return true;
}

void loadDseeApi() {
    void* handle = dlopen(kDseeResamplerLib, RTLD_NOW);
    if (handle == nullptr) {
        ALOGE("dlopen(%s) that bai: %s", kDseeResamplerLib, dlerror());
        return;
    }
    if (!resolveSym(handle, "_ZN7android14AudioResampler6createE14audio_format_tiiNS0_11src_qualityE",
                reinterpret_cast<void**>(&gApi.create))
            || !resolveSym(handle, "_ZN7android18AudioResamplerDSEE4initEv",
                reinterpret_cast<void**>(&gApi.init))
            || !resolveSym(handle, "_ZN7android18AudioResamplerDSEE13setSampleRateEi",
                reinterpret_cast<void**>(&gApi.setSampleRate))
            || !resolveSym(handle, "_ZN7android18AudioResamplerDSEE9setVolumeEff",
                reinterpret_cast<void**>(&gApi.setVolume))
            || !resolveSym(handle,
                "_ZN7android18AudioResamplerDSEE8resampleEPimPNS_19AudioBufferProviderE",
                reinterpret_cast<void**>(&gApi.resample))
            || !resolveSym(handle, "_ZN7android18AudioResamplerDSEE5resetEv",
                reinterpret_cast<void**>(&gApi.reset))
            || !resolveSym(handle, "_ZN7android18AudioResamplerDSEE12setParameterEii",
                reinterpret_cast<void**>(&gApi.setParameter))
            || !resolveSym(handle, "_ZN7android18AudioResamplerDSEED0Ev",
                reinterpret_cast<void**>(&gApi.destroy))) {
        return;
    }
    void* vtableSym = dlsym(handle, "_ZTVN7android18AudioResamplerDSEEE");
    if (vtableSym == nullptr) {
        ALOGE("dlsym(vtable DSEE) that bai: %s", dlerror());
        return;
    }
    gApi.vtable = reinterpret_cast<void**>(vtableSym) + 2;
}

// Lop boc: giu vtable cua libaudioprocessing, than ham chuyen tiep sang blob
class SonyDseeResampler : public AudioResampler {
public:
    static AudioResampler* create(int inChannelCount, int32_t sampleRate);

    ~SonyDseeResampler() override {
        if (mImpl != nullptr) {
            gApi.destroy(mImpl);
        }
    }

    void init() override {
        if (mImpl != nullptr) {
            gApi.init(mImpl);
        }
    }

    void setSampleRate(int32_t inSampleRate) override {
        if (mImpl != nullptr) {
            gApi.setSampleRate(mImpl, inSampleRate);
        }
    }

    void setVolume(float left, float right) override {
        if (mImpl != nullptr) {
            gApi.setVolume(mImpl, left, right);
        }
    }

    size_t resample(int32_t* out, size_t outFrameCount,
            AudioBufferProvider* provider) override {
        if (mImpl == nullptr) {
            return 0;
        }
        return gApi.resample(mImpl, out, outFrameCount, provider);
    }

    void reset() override {
        if (mImpl != nullptr) {
            gApi.reset(mImpl);
        }
    }

    void setParameter(int name, int value) override {
        if (mImpl != nullptr) {
            gApi.setParameter(mImpl, name, value);
        }
    }

private:
    SonyDseeResampler(int inChannelCount, int32_t sampleRate, void* impl)
          : AudioResampler(inChannelCount, sampleRate, DSEE_QUALITY), mImpl(impl) {}

    void* mImpl = nullptr;
};

AudioResampler* SonyDseeResampler::create(int inChannelCount, int32_t sampleRate) {
    void* impl = gApi.create(AUDIO_FORMAT_PCM_FLOAT, inChannelCount, sampleRate,
            static_cast<int>(DSEE_QUALITY));
    if (impl == nullptr) {
        ALOGE("blob create tra ve null (ch=%d sr=%d)", inChannelCount, sampleRate);
        return nullptr;
    }
    // Blob co the ha quality khi vuot ngan sach CPU -> kiem tra dung la DSEE
    void** vptr = *reinterpret_cast<void***>(impl);
    if (gApi.vtable != nullptr && vptr != gApi.vtable) {
        ALOGW("blob create khong tra ve AudioResamplerDSEE, huy object");
        reinterpret_cast<DestroyFn>(vptr[1])(impl);
        return nullptr;
    }
    ALOGI("sony_dsee_resampler_new ch=%d sr=%d ok=1", inChannelCount, sampleRate);
    return new SonyDseeResampler(inChannelCount, sampleRate, impl);
}

}  // namespace

}  // namespace android

extern "C" android::AudioResampler* sony_dsee_resampler_new(
        int inChannelCount, int32_t sampleRate) {
    std::call_once(android::gLoadOnce, android::loadDseeApi);
    if (android::gApi.create == nullptr) {
        ALOGE("sony_dsee_resampler_new bo qua: chua nap duoc %s", "libsonydseeaudioresampler.so");
        return nullptr;
    }
    return android::SonyDseeResampler::create(inChannelCount, sampleRate);
}
