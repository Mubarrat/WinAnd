#include <Windows.h>
#include <process.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <new>

#include "libc/pthread.h"
#include "libc/sched.h"
#include "libc/stdlib.h"
#include "libc/tls.h"
#include "libc/unistd.h"
#include "libc/errno.h"
#include "libc/signal/thread_mask.h"

namespace bionic {
void cleanup_pthread_keys();
void finalize_thread_destructors();
}

namespace {

constexpr int kNoThread = 3;
constexpr int kAgain = 11;
constexpr int kInvalid = 22;
constexpr int kDeadlock = 35;
constexpr int kRange = 34;
constexpr int kNotSupported = 95;
constexpr uint32_t kDetached = 1;
constexpr size_t kDefaultStackSize = 1024 * 1024;

struct Thread {
    pthread_t id;
    void* (BIONIC_CALL *start)(void*);
    void* argument;
    HANDLE handle = nullptr;
    void* result = nullptr;
    bool translated_gs = false;
    bool detached = false;
    bool joining = false;
    bool finished = false;
    bool stack_ready = false;
    bionic::ThreadSignals signals;
    pthread_attr_t stack{};

    ~Thread() {
        if (handle) CloseHandle(handle);
    }
};

std::atomic<pthread_t> next_id{1};
thread_local pthread_t current_id = 0;
thread_local Thread* current_thread = nullptr;
std::mutex threads_mutex;
std::condition_variable thread_started;
std::map<pthread_t, std::shared_ptr<Thread>> threads;

pthread_t allocate_id() {
    return next_id.fetch_add(1, std::memory_order_relaxed);
}

pthread_attr_t current_stack() {
    pthread_attr_t attr{};
    ULONG_PTR low, high;
    GetCurrentThreadStackLimits(&low, &high);
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQuery(&attr, &region, sizeof(region))) return attr;
    const auto base = reinterpret_cast<uintptr_t>(region.AllocationBase);
    if (!base || base >= high) return attr;
    attr.stack_base = region.AllocationBase;
    attr.stack_size = high - base;
    for (auto cursor = base; cursor < high;) {
        if (!VirtualQuery(reinterpret_cast<void*>(cursor), &region, sizeof(region)) ||
            region.AllocationBase != attr.stack_base) break;
        if (region.Protect & PAGE_GUARD) {
            attr.guard_size = region.RegionSize;
            break;
        }
        cursor = reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize;
    }
    return attr;
}

std::shared_ptr<Thread> find_live_thread(pthread_t id) {
    std::lock_guard lock(threads_mutex);
    const auto entry = threads.find(id);
    return entry != threads.end() && !entry->second->finished ? entry->second : nullptr;
}

void finish_thread(void* result) {
    bionic::finalize_thread_destructors();
    bionic::cleanup_pthread_keys();
    std::lock_guard lock(threads_mutex);
    auto* thread = current_thread;
    current_thread = nullptr;
    if (!thread) return;
    bionic::attach_thread_signals(nullptr);
    thread->result = result;
    thread->finished = true;
    if (thread->detached) threads.erase(thread->id);
}

unsigned __stdcall start_thread(void* context) {
    auto* thread = static_cast<Thread*>(context);
    current_thread = thread;
    current_id = thread->id;
    bionic::attach_thread_signals(&thread->signals);
    const auto stack = current_stack();
    {
        std::lock_guard lock(threads_mutex);
        thread->stack = stack;
        thread->stack_ready = true;
    }
    thread_started.notify_all();
    const winand::GuestFsScope tls;
    const winand::GuestGsTranslationScope gs(thread->translated_gs);
    void* result = thread->start(thread->argument);
    finish_thread(result);
    return 0;
}

} // namespace

int pthread_attr_init(pthread_attr_t* attr) {
    *attr = {};
    attr->stack_size = kDefaultStackSize;
    attr->guard_size = getpagesize();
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

int pthread_attr_getstack(const pthread_attr_t* attr, void** base, size_t* size) {
    *base = attr->stack_base;
    *size = attr->stack_size;
    return 0;
}

int pthread_attr_setguardsize(pthread_attr_t* attr, size_t size) {
    attr->guard_size = size;
    return 0;
}

int pthread_attr_getguardsize(const pthread_attr_t* attr, size_t* size) {
    *size = attr->guard_size;
    return 0;
}

int pthread_attr_getschedparam(const pthread_attr_t* attr, sched_param* param) {
    param->sched_priority = attr->sched_priority;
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
        thread->translated_gs = winand_guest_gs_translation_active();
        thread->detached = attr && (attr->flags & kDetached);
        thread->signals.blocked = bionic::thread_signal_mask();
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

int pthread_getattr_np(pthread_t id, pthread_attr_t* attr) {
    std::unique_lock lock(threads_mutex);
    if (id == pthread_self() && !current_thread) {
        lock.unlock();
        *attr = current_stack();
        return attr->stack_base ? 0 : kNotSupported;
    }
    const auto entry = threads.find(id);
    if (entry == threads.end() || entry->second->finished) return kNoThread;
    const auto thread = entry->second;
    thread_started.wait(lock, [&] { return thread->stack_ready; });
    if (thread->finished) return kNoThread;
    *attr = thread->stack;
    if (thread->detached) attr->flags |= kDetached;
    return attr->stack_base ? 0 : kNotSupported;
}

int pthread_gettid_np(pthread_t id) {
    if (id == pthread_self()) return static_cast<int>(GetCurrentThreadId());
    const auto thread = find_live_thread(id);
    const DWORD tid = thread ? GetThreadId(thread->handle) : 0;
    if (tid) return static_cast<int>(tid);
    errno = kNoThread;
    return -1;
}

extern "C" BIONIC_API int pthread_getschedparam(pthread_t id, int* policy, sched_param* param) {
    if (!policy || !param) return kInvalid;
    const auto tid = pthread_gettid_np(id);
    if (tid < 0) return errno;
    const int current = sched_getscheduler(tid);
    if (current < 0 || sched_getparam(tid, param) < 0) return errno;
    *policy = current;
    return 0;
}

extern "C" BIONIC_API int pthread_setschedparam(pthread_t id, int policy, const sched_param* param) {
    if (!param) return kInvalid;
    const auto tid = pthread_gettid_np(id);
    if (tid < 0) return errno;
    return sched_setscheduler(tid, policy, param) < 0 ? errno : 0;
}

extern "C" BIONIC_API int pthread_setschedprio(pthread_t id, int priority) {
    int policy;
    sched_param param{};
    const int result = pthread_getschedparam(id, &policy, &param);
    if (result) return result;
    param.sched_priority = priority;
    return pthread_setschedparam(id, policy, &param);
}

int pthread_getcpuclockid(pthread_t id, int* clock) {
    if (!clock) return kInvalid;
    const int saved = errno;
    const int tid = pthread_gettid_np(id);
    errno = saved;
    if (tid < 0) return kNoThread;
    if (tid > 0x0fffffff) return 75;
    *clock = static_cast<int>((~static_cast<uint32_t>(tid) << 3) | 6);
    return 0;
}

int pthread_kill(pthread_t id, int signal) {
    if (signal < 0 || signal > 64) return kInvalid;
    if (id == pthread_self()) {
        if (!signal) return 0;
        const int saved = errno;
        const int status = bionic_raise(signal);
        const int error = status == 0 ? 0 : errno;
        errno = saved;
        return error;
    }
    const auto target = find_live_thread(id);
    return target ? bionic::queue_thread_signal(target->signals, signal) : kNoThread;
}

int tgkill(int process, int tid, int signal) {
    int error = kNoThread;
    if (process <= 0 || tid <= 0 || signal < 0 || signal > 64) {
        error = kInvalid;
    } else if (process == getpid()) {
        if (tid == gettid()) {
            error = pthread_kill(pthread_self(), signal);
        } else {
            std::lock_guard lock(threads_mutex);
            for (const auto& [id, thread] : threads) {
                if (thread->finished || GetThreadId(thread->handle) != static_cast<DWORD>(tid))
                    continue;
                error = bionic::queue_thread_signal(thread->signals, signal);
                break;
            }
        }
    }
    if (!error) return 0;
    errno = error;
    return -1;
}

int pthread_getname_np(pthread_t id, char* name, size_t size) {
    constexpr size_t task_name_size = 16;
    if (!name) return kInvalid;
    if (size < task_name_size) return kRange;
    const auto other = id == pthread_self() ? nullptr : find_live_thread(id);
    if (id != pthread_self() && !other) return kNoThread;
    PWSTR description = nullptr;
    if (FAILED(GetThreadDescription(other ? other->handle : GetCurrentThread(), &description)))
        return kNoThread;
    const int converted = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, description, -1,
        name, static_cast<int>((std::min)(size, size_t{INT_MAX})), nullptr, nullptr);
    const bool unnamed = !*description;
    LocalFree(description);
    if (!converted) return kRange;
    if (unnamed) {
        const auto* program = getprogname();
        const auto length = (std::min)(std::strlen(program), task_name_size - 1);
        std::memcpy(name, program, length);
        name[length] = '\0';
    }
    return 0;
}

int pthread_setname_np(pthread_t id, const char* name) {
    if (!name) return kInvalid;
    wchar_t description[16];
    if (std::strlen(name) >= std::size(description)) return kRange;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, description,
            static_cast<int>(std::size(description)))) return kInvalid;
    const auto other = id == pthread_self() ? nullptr : find_live_thread(id);
    if (id != pthread_self() && !other) return kNoThread;
    return SUCCEEDED(SetThreadDescription(other ? other->handle : GetCurrentThread(), description))
        ? 0 : kNoThread;
}

void pthread_exit(void* result) {
    finish_thread(result);
    _endthreadex(0);
    bionic_abort();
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
