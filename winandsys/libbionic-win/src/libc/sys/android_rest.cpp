#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "libc/guest_callback.h"
#include "libc/unistd.h"
#include "libc/errno.h"

namespace {

std::atomic<int> fdsan_error_level{0};
std::atomic<bool> fdsan_table_enabled{false};
std::atomic<uintptr_t> fdtrack_hook{0};
std::atomic<bool> fdtrack_enabled{false};
std::atomic<bool> fdtrack_globally_enabled{false};

struct CrashDetail {
    const void* base = nullptr;
    char name[128]{};
    char data[256]{};
};
std::mutex crash_mutex;
std::vector<CrashDetail> crash_details;

} // namespace

extern "C" BIONIC_CALL int bionic_android_crash_detail_register(const void* detail) {
    if (!detail) { errno = 22; return -1; }
    std::lock_guard lock(crash_mutex);
    CrashDetail entry;
    entry.base = detail;
    crash_details.push_back(entry);
    return 0;
}
extern "C" BIONIC_CALL int bionic_android_crash_detail_unregister(const void* detail) {
    std::lock_guard lock(crash_mutex);
    for (size_t i = 0; i < crash_details.size(); ++i) {
        if (crash_details[i].base == detail) {
            crash_details.erase(crash_details.begin() + static_cast<long>(i));
            return 0;
        }
    }
    errno = 22;
    return -1;
}
extern "C" BIONIC_CALL int bionic_android_crash_detail_replace_name(const void* detail, const char* name) {
    std::lock_guard lock(crash_mutex);
    for (auto& entry : crash_details) {
        if (entry.base == detail) {
            std::snprintf(entry.name, sizeof(entry.name), "%s", name ? name : "");
            return 0;
        }
    }
    errno = 22;
    return -1;
}
extern "C" BIONIC_CALL int bionic_android_crash_detail_replace_data(const void* detail, const char* data) {
    std::lock_guard lock(crash_mutex);
    for (auto& entry : crash_details) {
        if (entry.base == detail) {
            std::snprintf(entry.data, sizeof(entry.data), "%s", data ? data : "");
            return 0;
        }
    }
    errno = 22;
    return -1;
}

extern "C" BIONIC_CALL int bionic_android_fdsan_get_error_level(void) { return fdsan_error_level.load(); }
extern "C" BIONIC_CALL void bionic_android_fdsan_set_error_level(int level) { fdsan_error_level.store(level); }
extern "C" BIONIC_CALL void* bionic_android_fdsan_get_fd_table(void) {
    static int table[1] = {0};
    return fdsan_table_enabled.load() ? static_cast<void*>(table) : nullptr;
}
extern "C" BIONIC_CALL int bionic_android_fdtrack_get_enabled(void) { return fdtrack_enabled.load() ? 1 : 0; }
extern "C" BIONIC_CALL void bionic_android_fdtrack_set_enabled(int enabled) {
    fdtrack_enabled.store(enabled != 0);
}
extern "C" BIONIC_CALL void bionic_android_fdtrack_set_globally_enabled(int enabled) {
    fdtrack_globally_enabled.store(enabled != 0);
    fdtrack_enabled.store(enabled != 0);
}
extern "C" BIONIC_CALL void* bionic_android_fdtrack_compare_exchange_hook(void* expected, void* desired) {
    uintptr_t current = expected ? *static_cast<uintptr_t*>(expected) : 0;
    (void)desired;
    // Compare-exchange on the hook slot itself (single-threaded init use).
    uintptr_t want = current;
    if (fdtrack_hook.compare_exchange_strong(want, desired ? *static_cast<uintptr_t*>(desired) : 0)) {
        if (expected) *static_cast<uintptr_t*>(expected) = current;
        return reinterpret_cast<void*>(current);
    }
    if (expected) *static_cast<uintptr_t*>(expected) = want;
    return nullptr;
}

extern "C" BIONIC_CALL int bionic_android_handle_signal(int signal, void* siginfo, void* context) {
    (void)signal; (void)siginfo; (void)context;
    return 0;
}
extern "C" BIONIC_CALL int bionic_android_run_on_all_threads(void* marker, void (*fn)(void*, void*), void* argument) {
    (void)marker;
    if (fn && !winand_invoke_guest_callback(fn, nullptr, argument)) {
        errno = 14;
        return -1;
    }
    return 0;
}
extern "C" BIONIC_CALL void* bionic_android_unsafe_frame_pointer_chase(void* frame_pointer) {
    return frame_pointer;
}
extern "C" BIONIC_CALL int bionic_android_net_res_stats_aggregate(void* stats, int count) {
    (void)stats; (void)count;
    return 0;
}
extern "C" BIONIC_CALL int bionic_android_net_res_stats_get_info_for_net(unsigned netid, void* info) {
    (void)netid;
    if (info) std::memset(info, 0, 64);
    return 0;
}
extern "C" BIONIC_CALL int bionic_android_net_res_stats_get_usable_servers(unsigned netid, void* servers) {
    (void)netid;
    if (servers) std::memset(servers, 0, 256);
    return 0;
}
extern "C" BIONIC_CALL int bionic__resolv_delete_cache_for_net(unsigned netid) { (void)netid; return 0; }
extern "C" BIONIC_CALL int bionic__resolv_flush_cache_for_net(unsigned netid) { (void)netid; return 0; }
extern "C" BIONIC_CALL int bionic__resolv_set_nameservers_for_net(unsigned netid, const char* nameservers, unsigned count) {
    (void)netid; (void)nameservers; (void)count;
    return 0;
}
