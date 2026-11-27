#include <Windows.h>
#include <process.h>
#include <atomic>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>

#include "libc/pthread.h"

namespace bionic {
void cleanup_pthread_keys();
}

namespace {

constexpr int kNoThread = 3;
constexpr int kAgain = 11;
constexpr int kInvalid = 22;
constexpr int kDeadlock = 35;
constexpr int kNotSupported = 95;
constexpr uint32_t kDetached = 1;
constexpr size_t kDefaultStackSize = 1024 * 1024;

struct Thread {
    pthread_t id;
    void* (BIONIC_CALL *start)(void*);
    void* argument;
    HANDLE handle = nullptr;
    void* result = nullptr;
    bool detached = false;
    bool joining = false;
    bool finished = false;

    ~Thread() {
        if (handle) CloseHandle(handle);
    }
};

std::atomic<pthread_t> next_id{1};
thread_local pthread_t current_id = 0;
thread_local Thread* current_thread = nullptr;
std::mutex threads_mutex;
std::map<pthread_t, std::shared_ptr<Thread>> threads;

pthread_t allocate_id() {
    return next_id.fetch_add(1, std::memory_order_relaxed);
}

void finish_thread(void* result) {
    bionic::cleanup_pthread_keys();
    std::lock_guard lock(threads_mutex);
    auto* thread = current_thread;
    current_thread = nullptr;
    if (!thread) return;
    thread->result = result;
    thread->finished = true;
    if (thread->detached) threads.erase(thread->id);
}

unsigned __stdcall start_thread(void* context) {
    auto* thread = static_cast<Thread*>(context);
    current_thread = thread;
    current_id = thread->id;
    void* result = thread->start(thread->argument);
    finish_thread(result);
    return 0;
}

} // namespace

int pthread_attr_init(pthread_attr_t* attr) {
    *attr = {};
    attr->stack_size = kDefaultStackSize;
    return 0;
}

int pthread_attr_destroy(pthread_attr_t* attr) {
    *attr = {};
    return 0;
}

int pthread_attr_getdetachstate(const pthread_attr_t* attr, int* state) {
    *state = (attr->flags & kDetached) ? PTHREAD_CREATE_DETACHED : PTHREAD_CREATE_JOINABLE;
    return 0;
}

int pthread_attr_setdetachstate(pthread_attr_t* attr, int state) {
    if (state != PTHREAD_CREATE_JOINABLE && state != PTHREAD_CREATE_DETACHED) return kInvalid;
    attr->flags = (attr->flags & ~kDetached) | (state == PTHREAD_CREATE_DETACHED ? kDetached : 0);
    return 0;
}

int pthread_attr_getstacksize(const pthread_attr_t* attr, size_t* size) {
    *size = attr->stack_size;
    return 0;
}

int pthread_attr_setstacksize(pthread_attr_t* attr, size_t size) {
    if (size < PTHREAD_STACK_MIN) return kInvalid;
    attr->stack_size = size;
    return 0;
}

int pthread_create(pthread_t* output, const pthread_attr_t* attr,
                   void* (BIONIC_CALL *start)(void*), void* argument) {
    const size_t stack = attr ? attr->stack_size : kDefaultStackSize;
    if (!output || !start || stack < PTHREAD_STACK_MIN ||
        stack > (std::numeric_limits<unsigned>::max)()) return kInvalid;
    if (attr && (attr->stack_base || (attr->flags & ~kDetached) ||
                 attr->sched_policy || attr->sched_priority)) return kNotSupported;
    try {
        auto thread = std::make_shared<Thread>();
        thread->id = allocate_id();
        thread->start = start;
        thread->argument = argument;
        thread->detached = attr && (attr->flags & kDetached);
        std::lock_guard lock(threads_mutex);
        threads.emplace(thread->id, thread);
        const auto handle = _beginthreadex(nullptr, static_cast<unsigned>(stack), start_thread,
                                           thread.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (!handle) {
            threads.erase(thread->id);
            return kAgain;
        }
        thread->handle = reinterpret_cast<HANDLE>(handle);
        *output = thread->id;
        return 0;
    } catch (const std::bad_alloc&) {
        return kAgain;
    }
}

pthread_t pthread_self(void) {
    if (!current_id) current_id = allocate_id();
    return current_id;
}

int pthread_equal(pthread_t left, pthread_t right) {
    return left == right;
}

void pthread_exit(void* result) {
    finish_thread(result);
    _endthreadex(0);
    std::abort();
}

int pthread_join(pthread_t id, void** result) {
    if (pthread_equal(id, pthread_self())) return kDeadlock;
    std::shared_ptr<Thread> thread;
    {
        std::lock_guard lock(threads_mutex);
        const auto entry = threads.find(id);
        if (entry == threads.end()) return kNoThread;
        thread = entry->second;
        if (thread->detached || thread->joining) return kInvalid;
        thread->joining = true;
    }
    const DWORD waited = WaitForSingleObject(thread->handle, INFINITE);
    std::lock_guard lock(threads_mutex);
    if (waited != WAIT_OBJECT_0) {
        thread->joining = false;
        return kInvalid;
    }
    if (result) *result = thread->result;
    threads.erase(id);
    return 0;
}

int pthread_detach(pthread_t id) {
    std::lock_guard lock(threads_mutex);
    const auto entry = threads.find(id);
    if (entry == threads.end()) return kNoThread;
    auto& thread = *entry->second;
    if (thread.detached || thread.joining) return kInvalid;
    thread.detached = true;
    if (thread.finished) threads.erase(entry);
    return 0;
}
