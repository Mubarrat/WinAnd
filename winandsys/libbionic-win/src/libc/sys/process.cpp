#include "libc/errno.h"
#include "libc/sched.h"
#include "libc/unistd.h"

namespace {

int unsupported() {
    errno = 38;
    return -1;
}

} // namespace

// Windows cannot clone the calling guest thread or replace its Linux process image.
int fork() { return unsupported(); }

int execve(const char*, char* const[], char* const[]) { return unsupported(); }

int execv(const char* path, char* const argv[]) { return execve(path, argv, nullptr); }

int unshare(int flags) {
    return flags == 0 ? 0 : unsupported();
}

// No guest Linux tracer backend is registered. The fixed SysV entry ignores varargs.
extern "C" BIONIC_CALL int64_t bionic_ptrace_unsupported(int) {
    return unsupported();
}
