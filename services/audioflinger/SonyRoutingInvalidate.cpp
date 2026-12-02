/*
 * Stock libar-pal coalesces invalidate_out_track via a worker thread with
 * vendor.audio.invalidate_sleep_{before,after,dsee_on} and
 * vendor.audio.invalidate_skip to defer framework invalidate to HAL-only.
 */
#define LOG_TAG "SonyRoutingInvalidate"

#include "SonyRoutingInvalidate.h"

#include "AudioFlinger.h"

#include <cutils/properties.h>
#include <pthread.h>
#include <time.h>
#include <utils/Log.h>

#include <cstdint>

namespace android {

namespace {

constexpr int kDefaultSleepBeforeUs = 100000;  // shorter than HAL 300ms — framework leads reroute
constexpr int kDefaultSleepAfterUs = 0;

pthread_t gWorkerThread{};
pthread_mutex_t gMutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t gCond{};
bool gCondInitialized = false;
bool gWorkerRunning = false;
bool gWorkerStarted = false;
bool gPending = false;
bool gInvalidateAllTracks = false;
int64_t gDeadlineNs = 0;
int gLastSleepBeforeUs = 0;
AudioFlinger* gAudioFlinger = nullptr;

int64_t nowMonotonicNs() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

struct timespec nsToTimespec(int64_t ns) {
    struct timespec ts {};
    ts.tv_sec = static_cast<time_t>(ns / 1000000000LL);
    ts.tv_nsec = static_cast<long>(ns % 1000000000LL);
    return ts;
}

// Khoi tao condvar theo CLOCK_MONOTONIC duoi gMutex
void ensureCondInitializedLocked() {
    if (gCondInitialized) {
        return;
    }
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&gCond, &attr);
    pthread_condattr_destroy(&attr);
    gCondInitialized = true;
}

int sonySleepUs(const char* prop, int defaultUs) {
    const int value = property_get_int32(prop, defaultUs);
    return value > 0 ? value : 0;
}

bool sonyFrameworkInvalidateSkipped() {
    return property_get_bool("vendor.audio.invalidate_skip", false);
}

void* workerEntry(void* /*arg*/) {
    pthread_mutex_lock(&gMutex);
    while (gWorkerRunning) {
        while (gWorkerRunning && !gPending) {
            pthread_cond_wait(&gCond, &gMutex);
        }
        if (!gWorkerRunning) {
            break;
        }

        // Cho co the ngat neu co deadline moi dai hon hoac shutdown
        const int64_t nowNs = nowMonotonicNs();
        if (nowNs < gDeadlineNs) {
            const struct timespec ts = nsToTimespec(gDeadlineNs);
            pthread_cond_timedwait(&gCond, &gMutex, &ts);
            continue;
        }

        AudioFlinger* af = gAudioFlinger;
        const bool invalidateAll = gInvalidateAllTracks;
        const int sleepBefore = gLastSleepBeforeUs;
        gPending = false;
        gInvalidateAllTracks = false;
        gDeadlineNs = 0;

        if (af == nullptr || sonyFrameworkInvalidateSkipped()) {
            ALOGV("%s: skip framework invalidate (hal-only or null af)", __func__);
            continue;
        }

        pthread_mutex_unlock(&gMutex);
        ALOGI("%s: invalidate music tracks all=%d sleep_before=%dus", __func__,
              invalidateAll ? 1 : 0, sleepBefore);
        af->invalidateMusicStreamsForSonyRouting(invalidateAll);

        const int sleepAfter =
                sonySleepUs("vendor.audio.invalidate_sleep_after", kDefaultSleepAfterUs);
        pthread_mutex_lock(&gMutex);
        if (sleepAfter > 0 && gWorkerRunning && !gPending) {
            const struct timespec afterTs =
                    nsToTimespec(nowMonotonicNs() + static_cast<int64_t>(sleepAfter) * 1000LL);
            pthread_cond_timedwait(&gCond, &gMutex, &afterTs);
        }
    }
    pthread_mutex_unlock(&gMutex);
    return nullptr;
}

void ensureWorkerStartedLocked() {
    if (gWorkerStarted) {
        return;
    }
    ensureCondInitializedLocked();
    gWorkerRunning = true;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_JOINABLE);
    const int rc = pthread_create(&gWorkerThread, &attr, workerEntry, nullptr);
    pthread_attr_destroy(&attr);
    if (rc == 0) {
        gWorkerStarted = true;
    } else {
        gWorkerRunning = false;
        ALOGE("%s: pthread_create failed: %d", __func__, rc);
    }
}

}  // namespace

void scheduleSonyMusicRoutingInvalidate(AudioFlinger* audioFlinger, bool invalidateAll,
                                        int sleepBeforeUsOverride) {
    if (audioFlinger == nullptr) {
        return;
    }
    const int sleepUs = (sleepBeforeUsOverride >= 0)
            ? sleepBeforeUsOverride
            : sonySleepUs("vendor.audio.invalidate_sleep_before", kDefaultSleepBeforeUs);
    const int64_t deadlineNs = nowMonotonicNs() + static_cast<int64_t>(sleepUs) * 1000LL;

    pthread_mutex_lock(&gMutex);
    gAudioFlinger = audioFlinger;
    if (invalidateAll) {
        gInvalidateAllTracks = true;
    }
    if (!gPending) {
        gPending = true;
        gDeadlineNs = deadlineNs;
        gLastSleepBeforeUs = sleepUs;
    } else {
        // Giu moc cho dai nhat khi gop yeu cau (tranh 100ms de mat dsee_off=120ms)
        if (deadlineNs > gDeadlineNs) {
            gDeadlineNs = deadlineNs;
            gLastSleepBeforeUs = sleepUs;
        }
    }
    ensureWorkerStartedLocked();
    pthread_cond_signal(&gCond);
    pthread_mutex_unlock(&gMutex);
}

void shutdownSonyMusicRoutingInvalidate() {
    pthread_t threadToJoin{};
    bool shouldJoin = false;
    {
        pthread_mutex_lock(&gMutex);
        ensureCondInitializedLocked();
        gWorkerRunning = false;
        gPending = false;
        gInvalidateAllTracks = false;
        gDeadlineNs = 0;
        gAudioFlinger = nullptr;
        shouldJoin = gWorkerStarted;
        gWorkerStarted = false;
        threadToJoin = gWorkerThread;
        pthread_cond_signal(&gCond);
        pthread_mutex_unlock(&gMutex);
    }
    // Doi worker ket thuc han truoc khi huy AudioFlinger de tranh UAF
    if (shouldJoin) {
        pthread_join(threadToJoin, nullptr);
    }
}

}  // namespace android
