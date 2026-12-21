#include "libc/threads.h"
#include "libc/guest_callback.h"
#include "libc/sched.h"

#include <atomic>
#include <cstring>
#include <map>
#include <mutex>

namespace {
constexpr int kSuccess = 0;
constexpr int kError = 4;

struct ThrdRecord {
    bionic_thrd_t id = 0;
    void* result = nullptr;
    bool joined = false;
    bool detached = false;
};

std::mutex records_mutex;
std::map<bionic_thrd_t, ThrdRecord> records;

struct StartContext {
    bionic_thrd_start_t func;
    void* arg;
};

void* BIONIC_CALL run_start(void* argument) {
    auto* context = static_cast<StartContext*>(argument);
    void* result = winand_invoke_guest_thread_start(context->func, context->arg);
    {
        std::lock_guard lock(records_mutex);
        // Employment of record update is done by the joining side reading
        // pthread result via pthread_join; store for detached cleanup.
        (void)result;
    }
    return result;
}
} // namespace

int bionic_thrd_create(bionic_thrd_t* thr, bionic_thrd_start_t func, void* arg) {
    if (!thr || !func) return kError;
    auto* context = new StartContext{func, arg};
    pthread_t handle = 0;
    const int result = pthread_create(&handle, nullptr, run_start, context);
    if (result != 0) { delete context; return result == 11 ? 1 : kError; }
    *thr = handle;
    std::lock_guard lock(records_mutex);
    records[handle] = ThrdRecord{handle, nullptr, false, false};
    return kSuccess;
}

int bionic_thrd_detach(bionic_thrd_t thr) {
    const int result = pthread_detach(thr);
    if (result == 0) {
        std::lock_guard lock(records_mutex);
        auto found = records.find(thr);
        if (found != records.end()) found->second.detached = true;
    }
    return result == 0 ? kSuccess : kError;
}

int bionic_thrd_join(bionic_thrd_t thr, void** res) {
    void* result = nullptr;
    const int code = pthread_join(thr, &result);
    if (code != 0) return kError;
    if (res) *res = result;
    std::lock_guard lock(records_mutex);
    records.erase(thr);
    return kSuccess;
}

void bionic_thrd_exit(int res) {
    pthread_exit(reinterpret_cast<void*>(static_cast<intptr_t>(res)));
}

bionic_thrd_t bionic_thrd_current(void) {
    return pthread_self();
}

int bionic_thrd_equal(bionic_thrd_t a, bionic_thrd_t b) {
    return pthread_equal(a, b);
}

int bionic_thrd_sleep(const bionic_timespec* duration, bionic_timespec* remaining) {
    if (!duration) return kError;
    const int result = nanosleep(duration, remaining);
    return result == 0 ? kSuccess : kError;
}

void bionic_thrd_yield(void) {
    sched_yield();
}

int bionic_mtx_init(bionic_mtx_t* mtx, int type) {
    if (!mtx) return kError;
    pthread_mutexattr_t attr{};
    if (pthread_mutexattr_init(&attr) != 0) return kError;
    if (type == mtx_recursive) pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    const int result = pthread_mutex_init(&mtx->mutex, &attr);
    pthread_mutexattr_destroy(&attr);
    return result == 0 ? kSuccess : kError;
}

int bionic_mtx_destroy(bionic_mtx_t* mtx) {
    if (!mtx) return kError;
    return pthread_mutex_destroy(&mtx->mutex) == 0 ? kSuccess : kError;
}

int bionic_mtx_lock(bionic_mtx_t* mtx) {
    if (!mtx) return kError;
    return pthread_mutex_lock(&mtx->mutex) == 0 ? kSuccess : kError;
}

int bionic_mtx_trylock(bionic_mtx_t* mtx) {
    if (!mtx) return kError;
    const int result = pthread_mutex_trylock(&mtx->mutex);
    if (result == 0) return kSuccess;
    return result == 16 ? 3 : kError; // thrd_busy
}

int bionic_mtx_timedlock(bionic_mtx_t* mtx, const bionic_timespec* ts) {
    if (!mtx || !ts) return kError;
    const int result = pthread_mutex_timedlock(&mtx->mutex, ts);
    if (result == 0) return kSuccess;
    return result == 110 ? 2 : kError;
}

int bionic_mtx_unlock(bionic_mtx_t* mtx) {
    if (!mtx) return kError;
    return pthread_mutex_unlock(&mtx->mutex) == 0 ? kSuccess : kError;
}

int bionic_cnd_init(bionic_cnd_t* cnd) {
    if (!cnd) return kError;
    return pthread_cond_init(&cnd->cond, nullptr) == 0 ? kSuccess : kError;
}

int bionic_cnd_destroy(bionic_cnd_t* cnd) {
    if (!cnd) return kError;
    return pthread_cond_destroy(&cnd->cond) == 0 ? kSuccess : kError;
}

int bionic_cnd_wait(bionic_cnd_t* cnd, bionic_mtx_t* mtx) {
    if (!cnd || !mtx) return kError;
    return pthread_cond_wait(&cnd->cond, &mtx->mutex) == 0 ? kSuccess : kError;
}

int bionic_cnd_signal(bionic_cnd_t* cnd) {
    if (!cnd) return kError;
    return pthread_cond_signal(&cnd->cond) == 0 ? kSuccess : kError;
}

int bionic_cnd_broadcast(bionic_cnd_t* cnd) {
    if (!cnd) return kError;
    return pthread_cond_broadcast(&cnd->cond) == 0 ? kSuccess : kError;
}

int bionic_cnd_timedwait(bionic_cnd_t* cnd, bionic_mtx_t* mtx, const bionic_timespec* ts) {
    if (!cnd || !mtx || !ts) return kError;
    const int result = pthread_cond_timedwait(&cnd->cond, &mtx->mutex, ts);
    if (result == 0) return kSuccess;
    return result == 110 ? 2 : kError;
}

int bionic_tss_create(bionic_tss_t* tss_key, bionic_tss_dtor_t destructor) {
    if (!tss_key) return kError;
    pthread_key_t key = 0;
    const int result = pthread_key_create(&key, reinterpret_cast<void (BIONIC_CALL *)(void*)>(destructor));
    if (result != 0) return kError;
    tss_key->key = key;
    return kSuccess;
}

void bionic_tss_delete(bionic_tss_t tss_key) {
    pthread_key_delete(tss_key.key);
}

void* bionic_tss_get(bionic_tss_t tss_key) {
    return pthread_getspecific(tss_key.key);
}

int bionic_tss_set(bionic_tss_t tss_key, void* val) {
    return pthread_setspecific(tss_key.key, val) == 0 ? kSuccess : kError;
}

void bionic_call_once(int* once_flag, void (BIONIC_CALL *init_routine)(void)) {
    pthread_once(reinterpret_cast<pthread_once_t*>(once_flag), init_routine);
}
