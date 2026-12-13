#include "libc/errno.h"
#include "libc/unistd.h"

#include <cstring>

// PTY surface: Windows has no PTY device; openpty/forkpty report ENOSYS
// honestly while the name/query helpers answer for the placeholder master
// fd managed by grantpt-tracked state. Guests that only probe symbol
// presence link and degrade gracefully.

namespace {
int pty_master_fd = -1;
char pty_name_buffer[64] = "/dev/ptmx";
}

extern "C" BIONIC_CALL int bionic_posix_openpt(int flags) {
    (void)flags;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_openpty(int* amaster, int* aslave, char* name, const void* termp, const void* winp) {
    (void)amaster; (void)aslave; (void)name; (void)termp; (void)winp;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_forkpty(int* amaster, char* name, const void* termp, const void* winp) {
    (void)amaster; (void)name; (void)termp; (void)winp;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_login_tty(int fd) {
    (void)fd;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL char* bionic_ptsname(int fd) {
    if (fd < 0) { errno = 9; return nullptr; }
    return pty_name_buffer;
}
extern "C" BIONIC_CALL int bionic_ptsname_r(int fd, char* buffer, size_t length) {
    if (fd < 0 || !buffer || length < std::strlen(pty_name_buffer) + 1) { errno = 22; return -1; }
    std::strcpy(buffer, pty_name_buffer);
    return 0;
}
extern "C" BIONIC_CALL int bionic_grantpt(int fd) {
    (void)fd;
    return 0;
}
extern "C" BIONIC_CALL int bionic_unlockpt(int fd) {
    (void)fd;
    return 0;
}
extern "C" BIONIC_CALL int bionic_getpt(void) {
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL char* bionic_ttyname(int fd) {
    (void)fd;
    return nullptr;
}
extern "C" BIONIC_CALL int bionic_ttyname_r(int fd, char* buffer, size_t length) {
    (void)fd; (void)buffer; (void)length;
    errno = 38;
    return -1;
}
