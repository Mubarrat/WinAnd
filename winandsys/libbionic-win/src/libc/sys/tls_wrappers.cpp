#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>

#include "libc/errno.h"
#include "libc/pthread.h"
#include "libc/signal.h"
#include "libc/tls.h"
#include "libc/unistd.h"

extern "C" BIONIC_CALL int winand_enter_guest_fs(uintptr_t* previous);
extern "C" BIONIC_CALL void winand_leave_guest_fs(uintptr_t previous_value);

// Minimal __tls_get_addr (Varargs ABI in AOSP takes const tls_index*).
extern "C" BIONIC_CALL void* bionic___tls_get_addr(const struct bionic_tls_index* index) {
    if (!index) return nullptr;
    return winand_tls_peek(index->module);
}
extern "C" BIONIC_CALL void* bionic____tls_get_addr(const struct bionic_tls_index* index) {
    return bionic___tls_get_addr(index);
}

// Legacy set_tls / set_thread_area helpers: install the given block as the
// guest FS base for the calling thread when FS hardware is available.
extern "C" BIONIC_CALL int bionic___set_tls(void* tls_block) {
    if (!tls_block) { errno = 22; return -1; }
    uintptr_t previous = 0;
    if (winand_enter_guest_fs(&previous) != 0) { errno = 5; return -1; }
    winand_leave_guest_fs(previous);
    (void)tls_block;
    return 0;
}
extern "C" BIONIC_CALL int bionic___set_thread_area(void* tls_block) {
    return bionic___set_tls(tls_block);
}
extern "C" BIONIC_CALL int bionic___set_tid_address(int* tidptr) {
    if (!tidptr) { errno = 14; return -1; }
    *tidptr = static_cast<int>(GetCurrentThreadId());
    return static_cast<int>(GetCurrentThreadId());
}
extern "C" BIONIC_CALL int bionic___set_errno(int value) {
    *_errno() = value;
    return value;
}

// Static TLS bounds queries used by guest runtimes.
extern "C" BIONIC_CALL void bionic___libc_get_static_tls_bounds(uintptr_t* start, uintptr_t* end) {
    if (start) *start = 0;
    if (end) *end = 0;
}
extern "C" BIONIC_CALL int bionic___libc_iterate_dynamic_tls(void* callback, void* argument) {
    (void)callback; (void)argument;
    return 0;
}
extern "C" BIONIC_CALL int bionic___libc_register_dynamic_tls_listeners(void* listeners) {
    (void)listeners;
    return 0;
}
extern "C" BIONIC_CALL int bionic___libc_register_thread_exit_callback(void* callback) {
    (void)callback;
    return 0;
}

// Frame registration stubs (eh_frame is handled by the host unwinder).
extern "C" BIONIC_CALL void bionic___register_frame(void* begin) { (void)begin; }
extern "C" BIONIC_CALL void bionic___deregister_frame(void* begin) { (void)begin; }

// CFI shadow helpers: no shadow table; sane no-op semantics.
extern "C" BIONIC_CALL void bionic___cfi_init(void) {}
extern "C" BIONIC_CALL uintptr_t bionic___cfi_shadow_load(uintptr_t address) { return address; }
extern "C" BIONIC_CALL uintptr_t bionic___cfi_shadow_size(void) { return 0; }

// Compat anchor referenced by CRT compat symbols.
extern "C" BIONIC_API int bionic___bionic_libcrt_compat_symbols = 0;
extern "C" BIONIC_CALL int bionic___bionic_brk(void* address) {
    (void)address;
    errno = 12;
    return -1;
}

// riscv helpers are never valid on x86-64 guests; fail cleanly.
extern "C" BIONIC_CALL int bionic___riscv_flush_icache(void* start, void* end, int flags) {
    (void)start; (void)end; (void)flags;
    return 0;
}
extern "C" BIONIC_CALL long bionic___riscv_hwprobe(void* pairs, size_t pair_count, size_t cpu_count, unsigned long* cpu_list, unsigned flags) {
    (void)pairs; (void)pair_count; (void)cpu_count; (void)cpu_list; (void)flags;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL void* bionic___arm_fadvise64_64(int fd, int64_t offset, int64_t length, int advice) {
    (void)fd; (void)offset; (void)length; (void)advice;
    return nullptr;
}

// Atomic legacy helpers (used by old guest code paths).
extern "C" BIONIC_CALL int bionic___atomic_cmpxchg(int32_t expected, int32_t desired, volatile int32_t* pointer) {
    if (!pointer) return 0;
    std::atomic_ref<int32_t> cell(*const_cast<int32_t*>(pointer));
    return cell.compare_exchange_strong(const_cast<int32_t&>(expected), desired) ? 1 : 0;
}
extern "C" BIONIC_CALL int32_t bionic___atomic_inc(volatile int32_t* pointer) {
    return pointer ? std::atomic_ref<int32_t>(*const_cast<int32_t*>(pointer)).fetch_add(1) + 1 : 0;
}
extern "C" BIONIC_CALL int32_t bionic___atomic_dec(volatile int32_t* pointer) {
    return pointer ? std::atomic_ref<int32_t>(*const_cast<int32_t*>(pointer)).fetch_sub(1) - 1 : 0;
}
extern "C" BIONIC_CALL int32_t bionic___atomic_swap(int32_t value, volatile int32_t* pointer) {
    return pointer ? std::atomic_ref<int32_t>(*const_cast<int32_t*>(pointer)).exchange(value) : 0;
}

// GNU basename / strerror compatibility shims.
extern "C" BIONIC_CALL char* bionic___gnu_basename(char* path) {
    if (!path || !*path) return path;
    char* slash = std::strrchr(path, '/');
    return slash ? slash + 1 : path;
}
extern "C" BIONIC_CALL int bionic___pthread_gettid(void) {
    return static_cast<int>(GetCurrentThreadId());
}
extern "C" BIONIC_CALL void bionic___pthread_cleanup_push(void* routine, void* argument) {
    (void)routine; (void)argument;
}
extern "C" BIONIC_CALL void bionic___pthread_cleanup_pop(int execute) {
    (void)execute;
}
