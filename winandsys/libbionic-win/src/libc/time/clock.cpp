#include "libc/time/clock.h"
#include "libc/sys/time.h"
#include "libc/unistd.h"

#include <algorithm>
#include <cstring>
#include <bit>
#include <limits>
#include "libc/errno.h"

namespace {

constexpr uint64_t kTicksPerSecond = 10000000;
constexpr uint64_t kUnixEpoch = 116444736000000000;
constexpr int64_t kNanosPerSecond = 1000000000;

using PreciseUnbiasedTime = void (WINAPI*)(PULONGLONG);

PreciseUnbiasedTime precise_unbiased_time() {
    static const auto query = [] {
        const auto module = GetModuleHandleW(L"kernelbase.dll");
        return module ? std::bit_cast<PreciseUnbiasedTime>(
            GetProcAddress(module, "QueryUnbiasedInterruptTimePrecise")) : nullptr;
    }();
    return query;
}

uint64_t file_ticks(const FILETIME& time) {
    return (uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime;
}

bionic_timespec from_ticks(uint64_t ticks) {
    return {static_cast<int64_t>(ticks / kTicksPerSecond),
            static_cast<int64_t>((ticks % kTicksPerSecond) * 100)};
}

bool is_cpu_clock(int clock) {
    return clock == CLOCK_PROCESS_CPUTIME_ID || clock == CLOCK_THREAD_CPUTIME_ID ||
        (clock < 0 && (clock & 3) < 3);
}

int read_cpu_clock(int clock, bionic_timespec* result) {
    const bool thread = clock == CLOCK_THREAD_CPUTIME_ID || (clock < 0 && (clock & 4));
    const DWORD id = clock < 0 ? (~static_cast<uint32_t>(clock) >> 3) : 0;
    HANDLE handle = thread ? GetCurrentThread() : GetCurrentProcess();
    if (id) {
        handle = thread ? OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id)
                        : OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
        if (!handle) return GetLastError() == ERROR_ACCESS_DENIED ? 13 : 22;
        if (thread && GetProcessIdOfThread(handle) != GetCurrentProcessId()) {
            CloseHandle(handle);
            return 22;
        }
    }
    FILETIME created{}, exited{}, kernel{}, user{};
    const BOOL read = thread ? GetThreadTimes(handle, &created, &exited, &kernel, &user)
                             : GetProcessTimes(handle, &created, &exited, &kernel, &user);
    if (id) CloseHandle(handle);
    if (!read) return 22;
    if (result) {
        const bool user_only = clock < 0 && (clock & 3) == 1;
        *result = from_ticks(file_ticks(user) + (user_only ? 0 : file_ticks(kernel)));
    }
    return 0;
}

bionic_timespec now(int clock) {
    uint64_t ticks = 0;
    if (clock == CLOCK_REALTIME) {
        FILETIME time;
        GetSystemTimePreciseAsFileTime(&time);
        ticks = file_ticks(time);
        if (ticks < kUnixEpoch) {
            const auto before_epoch = kUnixEpoch - ticks;
            const auto seconds = (before_epoch + kTicksPerSecond - 1) / kTicksPerSecond;
            return {-static_cast<int64_t>(seconds),
                    static_cast<int64_t>((seconds * kTicksPerSecond - before_epoch) * 100)};
        }
        ticks -= kUnixEpoch;
    } else if (const auto precise = precise_unbiased_time()) {
        precise(&ticks);
    } else {
        QueryUnbiasedInterruptTime(&ticks);
    }
    return from_ticks(ticks);
}

} // namespace

namespace bionic {

bool supported_clock(int clock) {
    return clock == CLOCK_REALTIME || clock == CLOCK_MONOTONIC;
}

bool valid_deadline(const bionic_timespec* deadline) {
    return !deadline || (deadline->tv_nsec >= 0 && deadline->tv_nsec < kNanosPerSecond);
}

DWORD wait_milliseconds(int clock, const bionic_timespec* deadline) {
    if (!deadline) return INFINITE;
    const auto current = now(clock);
    if (deadline->tv_sec < current.tv_sec ||
        (deadline->tv_sec == current.tv_sec && deadline->tv_nsec <= current.tv_nsec)) return 0;
    const auto seconds = static_cast<uint64_t>(deadline->tv_sec) -
                         static_cast<uint64_t>(current.tv_sec);
    // Recheck wall-clock deadlines periodically because the system clock may change.
    const DWORD cap = clock == CLOCK_REALTIME ? 250 : INFINITE - 1;
    if (seconds > uint64_t{cap} / 1000 + 1) return cap;
    const auto nanos = static_cast<int64_t>(seconds * kNanosPerSecond) +
                       deadline->tv_nsec - current.tv_nsec;
    return static_cast<DWORD>((std::min)(static_cast<uint64_t>((nanos + 999999) / 1000000),
                                         uint64_t{cap}));
}

} // namespace bionic

int clock_gettime(int clock, struct bionic_timespec* result) {
    if (result && is_cpu_clock(clock)) {
        const int error = read_cpu_clock(clock, result);
        if (!error) return 0;
        errno = error;
        return -1;
    }
    if (!result || !bionic::supported_clock(clock)) {
        errno = result ? 22 : 14;
        return -1;
    }
    *result = now(clock);
    return 0;
}

int gettimeofday(bionic_timeval* value, void* timezone) {
    if (value) {
        const auto current = now(CLOCK_REALTIME);
        *value = {current.tv_sec, current.tv_nsec / 1000};
    }
    if (timezone) {
        // The legacy kernel timezone is independent of local civil-time settings.
        const int32_t utc[2]{};
        std::memcpy(timezone, utc, sizeof(utc));
    }
    return 0;
}

extern "C" BIONIC_API int64_t bionic_time(int64_t* output) {
    const auto seconds = now(CLOCK_REALTIME).tv_sec;
    if (output) *output = seconds;
    return seconds;
}

extern "C" BIONIC_CALL int bionic_timespec_get(bionic_timespec* result, int base) {
    constexpr int time_utc = 1;
    return base == time_utc && clock_gettime(CLOCK_REALTIME, result) == 0 ? time_utc : 0;
}

int clock_getres(int clock, struct bionic_timespec* resolution) {
    if (is_cpu_clock(clock)) {
        const int error = read_cpu_clock(clock, nullptr);
        if (error) {
            errno = error;
            return -1;
        }
        if (resolution) *resolution = {0, 100};
        return 0;
    }
    if (!bionic::supported_clock(clock)) {
        errno = 22;
        return -1;
    }
    if (resolution) {
        int64_t nanos = 100;
        if (clock == CLOCK_MONOTONIC && !precise_unbiased_time()) {
            DWORD adjustment = 0;
            DWORD increment = 0;
            BOOL disabled = FALSE;
            if (GetSystemTimeAdjustment(&adjustment, &increment, &disabled) && increment) {
                nanos = static_cast<int64_t>(increment) * 100;
            }
        }
        *resolution = {nanos / kNanosPerSecond, nanos % kNanosPerSecond};
    }
    return 0;
}

int clock_nanosleep(int clock, int flags, const bionic_timespec* duration, bionic_timespec*) {
    if (!bionic::supported_clock(clock) || (flags & ~TIMER_ABSTIME)) return 22;
    if (!duration) return 14;
    if (duration->tv_sec < 0 || !bionic::valid_deadline(duration)) return 22;

    bionic_timespec deadline = *duration;
    if (!(flags & TIMER_ABSTIME)) {
        // Relative sleeps remain unaffected by wall-clock changes.
        clock = CLOCK_MONOTONIC;
        const auto start = now(clock);
        deadline.tv_nsec += start.tv_nsec;
        const auto carry = deadline.tv_nsec / kNanosPerSecond;
        deadline.tv_nsec %= kNanosPerSecond;
        const auto seconds = start.tv_sec + carry;
        if (deadline.tv_sec > (std::numeric_limits<int64_t>::max)() - seconds) return 75;
        deadline.tv_sec += seconds;
    }
    while (const DWORD timeout = bionic::wait_milliseconds(clock, &deadline)) Sleep(timeout);
    return 0;
}

int nanosleep(const bionic_timespec* duration, bionic_timespec* remainder) {
    const int status = clock_nanosleep(CLOCK_MONOTONIC, 0, duration, remainder);
    if (status == 0) return 0;
    errno = status;
    return -1;
}

unsigned int sleep(unsigned int seconds) {
    const bionic_timespec duration{seconds, 0};
    return nanosleep(&duration, nullptr) == 0 ? 0 : seconds;
}

int usleep(unsigned int microseconds) {
    const bionic_timespec duration{microseconds / 1000000,
                                  static_cast<int64_t>(microseconds % 1000000) * 1000};
    return nanosleep(&duration, nullptr);
}
