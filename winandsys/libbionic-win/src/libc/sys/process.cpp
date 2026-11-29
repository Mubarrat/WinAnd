#include "libc/sched.h"
#include "libc/unistd.h"
#include "libc/sys/mount.h"
#include "libc/stdlib.h"

#include <new>
#include <string>
#include <string_view>

#include "libc/errno.h"

namespace {

int unsupported() {
    errno = 38;
    return -1;
}

} // namespace

// Windows cannot clone the calling guest thread or replace its Linux process image.
int fork() { return unsupported(); }
int vfork() { return fork(); }

int execve(const char*, char* const[], char* const[]) { return unsupported(); }

int execv(const char* path, char* const argv[]) { return execve(path, argv, nullptr); }

int execvp(const char* file, char* const argv[]) {
    if (!file || !*file) {
        errno = file ? 2 : 14;
        return -1;
    }
    const std::string_view name(file);
    if (name.find('/') != name.npos) return execv(file, argv);
    try {
        const auto* configured = bionic_getenv("PATH");
        std::string_view paths = configured ? configured : "/system/bin:/system/xbin";
        bool denied = false;
        for (;;) {
            const auto separator = paths.find(':');
            const auto directory = paths.substr(0, separator);
            std::string candidate(directory);
            if (!candidate.empty() && candidate.back() != '/') candidate += '/';
            candidate += name;
            if (access(candidate.c_str(), X_OK) == 0) return execv(candidate.c_str(), argv);
            if (errno == 13) denied = true;
            else if (errno != 2 && errno != 20) return -1;
            if (separator == paths.npos) break;
            paths.remove_prefix(separator + 1);
        }
        errno = denied ? 13 : 2;
        return -1;
    } catch (const std::bad_alloc&) {
        errno = 12;
        return -1;
    }
}

int mount(const char*, const char*, const char*, uint64_t, const void*) {
    return unsupported();
}

int umount2(const char*, int) {
    return unsupported();
}

int unshare(int flags) {
    return flags == 0 ? 0 : unsupported();
}

// No guest Linux tracer backend is registered. The fixed SysV entry ignores varargs.
extern "C" BIONIC_CALL int64_t bionic_ptrace_unsupported(int) {
    return unsupported();
}
