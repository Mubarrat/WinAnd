#include "libc/bionic_config.h"
#include "libc/sched.h"
#include "libc/unistd.h"
#include "libc/stdlib.h"
#include "libc/sys/stat.h"

#include <Windows.h>
#include <TlHelp32.h>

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
// Honest default is full exposure; allowFork only records intent for a future
// guest fork backend and does not change the ENOSYS result today.
int fork() {
    (void)bionic::exposure_config().allow_fork;
    return unsupported();
}
int vfork() { return fork(); }

int clone(int (BIONIC_CALL *entry)(void*), void* child_stack, int, void*, ...) {
    if (!entry || !child_stack) {
        errno = 22;
        return -1;
    }
    return unsupported();
}

int getppid() {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        errno = 5;
        return -1;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID == GetCurrentProcessId()) {
                CloseHandle(snapshot);
                return static_cast<int>(entry.th32ParentProcessID);
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    errno = 5;
    return -1;
}

int setsid() {
    return getpid();
}

int bionic_mkfifo(const char* path, uint32_t) {
    if (!path) {
        errno = 14;
        return -1;
    }
    return unsupported();
}

int execve(const char*, char* const[], char* const[]) {
    (void)bionic::exposure_config().allow_exec;
    return unsupported();
}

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

int unshare(int flags) {
    return flags == 0 ? 0 : unsupported();
}

// No guest Linux tracer backend is registered. The fixed SysV entry ignores varargs.
extern "C" BIONIC_CALL int64_t bionic_ptrace_unsupported(int) {
    return unsupported();
}
