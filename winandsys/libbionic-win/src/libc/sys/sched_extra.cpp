#include "libc/sched.h"
#include "libc/time.h"

#include <cstring>

#include "libc/errno.h"

namespace {
constexpr int kInvalid = 22;
constexpr int kNotSupported = 95;
constexpr int kProcessCpuClock = 2;
}

int sched_setparam(int thread, const sched_param* param) {
    if (!param) { errno = kInvalid; return -1; }
    const int policy = sched_getscheduler(thread);
    if (policy < 0) return -1;
    return sched_setscheduler(thread, policy, param);
}

int sched_rr_get_interval(int thread, void* interval) {
    (void)thread;
    if (!interval) { errno = kInvalid; return -1; }
    auto* ts = static_cast<bionic_timespec*>(interval);
    *ts = {0, 100000000}; // 100ms quantum approximation
    return 0;
}

int sched_getattr(int thread, sched_attr* attr, unsigned int flags) {
    (void)flags;
    if (!attr) { errno = kInvalid; return -1; }
    const int policy = sched_getscheduler(thread);
    if (policy < 0) return -1;
    std::memset(attr, 0, sizeof(*attr));
    attr->size = sizeof(*attr);
    attr->sched_policy = static_cast<uint32_t>(policy);
    sched_param param{};
    if (sched_getparam(thread, &param) == 0) attr->sched_priority = static_cast<uint32_t>(param.sched_priority);
    attr->sched_nice = 0;
    attr->sched_runtime = 0;
    attr->sched_deadline = 0;
    attr->sched_period = 0;
    return 0;
}

int sched_setattr(int thread, const sched_attr* attr, unsigned int flags) {
    (void)flags;
    if (!attr) { errno = kInvalid; return -1; }
    sched_param param{};
    param.sched_priority = static_cast<int>(attr->sched_priority);
    return sched_setscheduler(thread, static_cast<int>(attr->sched_policy), &param);
}
