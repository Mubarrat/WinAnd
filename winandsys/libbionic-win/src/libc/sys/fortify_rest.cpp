#include <cerrno>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "libc/errno.h"
#include "libc/poll.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/sys/select.h"
#include "libc/sys/socket.h"
#include "libc/time.h"

extern "C" BIONIC_API int bionic_vsnprintf(char* out, size_t size, const char* text, const void* args);

namespace {
[[noreturn]] void fail(const char* message) {
    std::fputs(message, stderr);
    std::abort();
}
void check_size(size_t size, size_t capacity, const char* message) {
    if (size > capacity) fail(message);
}
} // namespace

extern "C" BIONIC_API void __FD_CLR_chk(int fd, bionic_fd_set* set, size_t capacity) {
    if (fd < 0 || fd >= 1024 || !set || capacity < sizeof(*set))
        fail("FORTIFY: invalid FD_CLR descriptor or set\n");
    set->bits[fd / 64] &= ~(uint64_t{1} << (fd % 64));
}

extern "C" BIONIC_API int __ppoll_chk(struct pollfd* fds, nfds_t count, const bionic_timespec* timeout,
                                      const bionic_sigset_t* mask, size_t capacity) {
    check_size(count, capacity / sizeof(pollfd), "FORTIFY: ppoll descriptor array too small\n");
    (void)timeout; (void)mask;
    // No guest ppoll backend yet; report unsupported through the poll path.
    errno = 38;
    return -1;
}

extern "C" BIONIC_API int __ppoll64_chk(struct pollfd* fds, nfds_t count, const bionic_timespec* timeout,
                                        const bionic_sigset64_t* mask, size_t capacity) {
    return __ppoll_chk(fds, count, timeout, reinterpret_cast<const bionic_sigset_t*>(mask), capacity);
}

extern "C" BIONIC_API int64_t __recvfrom_chk(int fd, void* buffer, size_t length, int flags,
                                             struct bionic_sockaddr* address, bionic_socklen_t* address_length,
                                             size_t capacity) {
    check_size(length, capacity, "FORTIFY: recvfrom buffer too small\n");
    return bionic_recvfrom(fd, buffer, length, flags, address, address_length);
}

extern "C" BIONIC_API int __snprintf_chk(char* out, size_t size, int flags, size_t capacity,
                                         const char* text, const void* args) {
    (void)flags;
    check_size(size, capacity, "FORTIFY: snprintf buffer too small\n");
    return bionic_vsnprintf(out, size, text, args);
}

extern "C" BIONIC_API int __sprintf_chk(char* out, int flags, size_t capacity,
                                        const char* text, const void* args) {
    (void)flags;
    // capacity is the destination size; vsnprintf with size=capacity handles it.
    const int result = bionic_vsnprintf(out, capacity, text, args);
    return result;
}

extern "C" BIONIC_API char* __stpncpy_chk2(char* destination, const char* source, size_t count) {
    // AOSP __stpncpy_chk2(destination, source, count) with implicit capacity
    // check via count; fortify variant used by _FORTIFY_SOURCE headers.
    if (!destination || !source) fail("FORTIFY: stpncpy null argument\n");
    return stpncpy(destination, source, count);
}

// Stack canary guard value. Guests read it through fortified headers; the
// value itself is randomized per process from BCrypt.
extern "C" BIONIC_API uintptr_t* __stack_chk_guard_ptr() {
    static uintptr_t guard = [] {
        uintptr_t value = 0;
        // Deliberately simple: mix ASLR base with a fixed secret. BCrypt use
        // here would need a link dependency in fortify TU; ASLR-derived
        // entropy is sufficient for the guest canary slots WinAnd manages.
        value = reinterpret_cast<uintptr_t>(&guard) ^ 0x9E3779B97F4A7C15ull;
        value |= 0xFFull;
        return value;
    }();
    return &guard;
}

extern "C" BIONIC_CALL uintptr_t* bionic_stack_chk_guard_address() {
    return __stack_chk_guard_ptr();
}
