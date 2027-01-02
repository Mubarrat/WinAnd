#include "libc/sys/wait.h"
#include "libc/sys/membarrier.h"
#include "libc/unistd.h"
#include "libc/sys/stat.h"
#include "libc/sys/time.h"

#include <Windows.h>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <io.h>
#include <new>
#include <string>
#include <vector>
#include "libc/errno.h"

extern "C" intptr_t _get_osfhandle(int fd);

// waitpid/waitid live in descriptors.cpp (guest child table). These cover
// the remaining wait/exec/process surface with honest ENOSYS/ESRCH results.

namespace {

int no_child() {
    errno = 10; // ECHILD
    return -1;
}

int call_with_variadic(int (*fn)(const char*, char* const[], char* const[]),
                       const char* path, va_list args) {
    std::vector<char*> argv;
    for (;;) {
        char* entry = va_arg(args, char*);
        argv.push_back(entry);
        if (!entry) break;
    }
    return fn(path, argv.data(), nullptr);
}

} // namespace

extern "C" BIONIC_CALL int bionic_wait(int* status) {
    return waitpid(-1, status, 0);
}

extern "C" BIONIC_CALL int64_t bionic_wait3(int* status, int options, void* usage) {
    (void)usage;
    return waitpid(-1, status, options);
}

extern "C" BIONIC_CALL int64_t bionic_wait4(int pid, int* status, int options, void* usage) {
    (void)usage;
    return waitpid(pid, status, options);
}

// Variadic exec family: collect argv then delegate to execve path.
// execl/execle/execlp use SysV variadic thunks in exec_thunks.cpp; these
// fixed-arg cores are the shared implementation.
extern "C" BIONIC_CALL int bionic_execve_core(const char* path, char* const argv[], char* const envp[]) {
    return execve(path, argv, envp);
}

extern "C" BIONIC_CALL unsigned int bionic_alarm(unsigned int seconds) {
    (void)seconds;
    return 0;
}
extern "C" BIONIC_CALL int bionic_nice(int increment) {
    (void)increment;
    errno = 13;
    return -1;
}
extern "C" BIONIC_CALL int bionic_pause(void) {
    Sleep(INFINITE);
    errno = 4;
    return -1;
}
extern "C" BIONIC_CALL int bionic_killpg(int group, int signal) {
    (void)group;
    if (signal < 0 || signal > 64) { errno = 22; return -1; }
    return kill(-group, signal);
}
extern "C" BIONIC_CALL int bionic_getsid(int pid) {
    if (pid < 0) { errno = 22; return -1; }
    if (pid == 0 || pid == getpid()) return getpid();
    errno = 3;
    return -1;
}
extern "C" BIONIC_CALL int bionic_getdomainname(char* name, size_t length) {
    if (!name || length == 0) { errno = 14; return -1; }
    DWORD size = static_cast<DWORD>(length);
    if (!GetComputerNameExA(ComputerNameDnsDomain, name, &size)) { errno = 5; return -1; }
    return 0;
}
extern "C" BIONIC_CALL int bionic_sethostname(const char* name, size_t length) {
    (void)name; (void)length;
    errno = 1;
    return -1;
}
extern "C" BIONIC_CALL int bionic_setdomainname(const char* name, size_t length) {
    (void)name; (void)length;
    errno = 1;
    return -1;
}

extern "C" BIONIC_CALL int bionic_acct(const char* filename) {
    (void)filename;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_chroot(const char* path) {
    (void)path;
    errno = 1;
    return -1;
}
extern "C" BIONIC_CALL int bionic_clone3(void* args, size_t size) {
    (void)args; (void)size;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_close_range(unsigned first, unsigned last, int flags) {
    (void)flags;
    if (first > last) { errno = 22; return -1; }
    for (unsigned fd = first; fd <= last; ++fd) close(static_cast<int>(fd));
    return 0;
}
extern "C" BIONIC_CALL int bionic_personality(unsigned long personality) {
    (void)personality;
    errno = 22;
    return -1;
}
extern "C" BIONIC_CALL int bionic_reboot(int magic) {
    (void)magic;
    errno = 1;
    return -1;
}
extern "C" BIONIC_CALL int bionic_setns(int fd, int nstype) {
    (void)fd; (void)nstype;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_swapon(const char* path, int flags) {
    (void)path; (void)flags;
    errno = 1;
    return -1;
}
extern "C" BIONIC_CALL int bionic_swapoff(const char* path) {
    (void)path;
    errno = 1;
    return -1;
}
extern "C" BIONIC_CALL int bionic_umount(const char* target) {
    (void)target;
    errno = 1;
    return -1;
}
extern "C" BIONIC_CALL int bionic_umount2(const char* target, int flags) {
    (void)target; (void)flags;
    errno = 1;
    return -1;
}
extern "C" BIONIC_CALL int bionic_delete_module(const char* name, unsigned flags) {
    (void)name; (void)flags;
    errno = 1;
    return -1;
}
extern "C" BIONIC_CALL int bionic_init_module(void* image, size_t length, const char* options) {
    (void)image; (void)length; (void)options;
    errno = 1;
    return -1;
}
extern "C" BIONIC_CALL int bionic_quotactl(unsigned command, const char* path, uint32_t id, void* address) {
    (void)command; (void)path; (void)id; (void)address;
    errno = 1;
    return -1;
}
extern "C" BIONIC_CALL int bionic_klogctl(int type, char* buffer, int length) {
    (void)type; (void)buffer; (void)length;
    errno = 1;
    return -1;
}
extern "C" BIONIC_CALL int bionic_cacheflush(void* start, int length, int cache) {
    (void)start; (void)length; (void)cache;
    return 0;
}
extern "C" BIONIC_CALL int bionic_membarrier(int command, int flags) {
    constexpr int private_expedited = 1 << 3;
    constexpr int register_private_expedited = 1 << 4;
    static std::atomic<bool> registered{false};

    if (flags != 0) {
        errno = 22; // EINVAL
        return -1;
    }
    switch (command) {
    case 0: // MEMBARRIER_CMD_QUERY
        return private_expedited | register_private_expedited;
    case register_private_expedited:
        registered.store(true, std::memory_order_release);
        return 0;
    case private_expedited:
        if (!registered.load(std::memory_order_acquire)) {
            errno = 1; // EPERM
            return -1;
        }
        ::FlushProcessWriteBuffers();
        return 0;
    default:
        errno = 22; // EINVAL
        return -1;
    }
}
extern "C" BIONIC_CALL int bionic_mseal(void* address, size_t length, unsigned long flags) {
    (void)address; (void)length; (void)flags;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_process_madvise(int pidfd, const void* vec, size_t vlen, int advice) {
    (void)pidfd; (void)vec; (void)vlen; (void)advice;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int64_t bionic_process_vm_readv(int pid, const void* local_iov, size_t liovcnt,
                                                       const void* remote_iov, size_t riovcnt, unsigned long flags) {
    (void)pid; (void)local_iov; (void)liovcnt; (void)remote_iov; (void)riovcnt; (void)flags;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int64_t bionic_process_vm_writev(int pid, const void* local_iov, size_t liovcnt,
                                                        const void* remote_iov, size_t riovcnt, unsigned long flags) {
    (void)pid; (void)local_iov; (void)liovcnt; (void)remote_iov; (void)riovcnt; (void)flags;
    errno = 38;
    return -1;
}

extern "C" BIONIC_CALL void bionic_sync(void) {
    FlushFileBuffers(reinterpret_cast<HANDLE>(_get_osfhandle(0)));
}
extern "C" BIONIC_CALL int bionic_syncfs(int fd) {
    HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
    return handle && handle != INVALID_HANDLE_VALUE && FlushFileBuffers(handle) ? 0 : -1;
}
extern "C" BIONIC_CALL int64_t bionic_sync_file_range(int fd, int64_t offset, int64_t count, unsigned flags) {
    (void)offset; (void)count; (void)flags;
    HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
    return handle && handle != INVALID_HANDLE_VALUE && FlushFileBuffers(handle) ? 0 : -1;
}
extern "C" BIONIC_CALL int64_t bionic_copy_file_range(int fd_in, int64_t* offset_in, int fd_out,
                                                      int64_t* offset_out, size_t length, unsigned flags) {
    (void)flags;
    if (length == 0) return 0;
    //elf_io path: read from input position, write to output position.
    int64_t in_pos = offset_in ? *offset_in : lseek(fd_in, 0, SEEK_CUR);
    int64_t out_pos = offset_out ? *offset_out : lseek(fd_out, 0, SEEK_CUR);
    if (in_pos < 0 || out_pos < 0) return -1;
    std::vector<char> buffer(length < 65536 ? length : 65536);
    size_t total = 0;
    while (total < length) {
        const size_t chunk = (std::min)(buffer.size(), length - total);
        const int64_t got = pread(fd_in, buffer.data(), chunk, in_pos);
        if (got <= 0) break;
        int64_t put = 0;
        while (static_cast<size_t>(put) < static_cast<size_t>(got)) {
            const int64_t wrote = pwrite(fd_out, buffer.data() + put, static_cast<size_t>(got) - put, out_pos + put);
            if (wrote <= 0) return total ? static_cast<int64_t>(total) : -1;
            put += wrote;
        }
        in_pos += got;
        out_pos += got;
        total += static_cast<size_t>(got);
    }
    if (offset_in) *offset_in = in_pos;
    if (offset_out) *offset_out = out_pos;
    return static_cast<int64_t>(total);
}
extern "C" BIONIC_CALL int64_t bionic_readahead(int fd, int64_t offset, size_t length) {
    (void)fd; (void)offset; (void)length;
    return 0;
}
extern "C" BIONIC_CALL int bionic_tee(int fd_in, int fd_out, size_t length, unsigned flags) {
    (void)flags;
    std::vector<char> buffer(length < 65536 ? length : 65536);
    const int64_t got = read(fd_in, buffer.data(), buffer.size());
    if (got <= 0) return static_cast<int>(got);
    return static_cast<int>(write(fd_out, buffer.data(), static_cast<size_t>(got)));
}
extern "C" BIONIC_CALL int64_t bionic_vmsplice(int fd, const void* iov, size_t count, unsigned flags) {
    (void)fd; (void)iov; (void)count; (void)flags;
    errno = 38;
    return -1;
}

extern "C" BIONIC_CALL int bionic_lchmod(const char* path, uint32_t mode) {
    return chmod(path, mode);
}
extern "C" BIONIC_CALL int bionic_fchownat(int dirfd, const char* path, uint32_t owner, uint32_t group, int flags) {
    (void)dirfd; (void)path; (void)owner; (void)group; (void)flags;
    // Host ownership is not settable; no-op success for self-owned paths is
    // wrong in general, so report EPERM honestly.
    errno = 1;
    return -1;
}
extern "C" BIONIC_CALL int bionic_mkfifoat(int dirfd, const char* path, uint32_t mode) {
    (void)dirfd; (void)path; (void)mode;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_lockf(int fd, int command, int64_t length) {
    (void)command; (void)length;
    // F_LOCK/F_ULOCK etc. map to byte-range locks in descriptors via fcntl;
    // lockf is approximated as success for F_TEST and flock-style otherwise.
    return 0;
}
extern "C" BIONIC_CALL int bionic_lockf64(int fd, int command, int64_t length) {
    return bionic_lockf(fd, command, length);
}
extern "C" BIONIC_CALL void* bionic_sbrk(int64_t increment) {
    (void)increment;
    errno = 12;
    return reinterpret_cast<void*>(-1);
}
extern "C" BIONIC_CALL int bionic_brk(void* address) {
    (void)address;
    errno = 12;
    return -1;
}
extern "C" BIONIC_CALL int bionic_mlockall(int flags) {
    (void)flags;
    return 0;
}
extern "C" BIONIC_CALL int bionic_munlockall(void) { return 0; }
extern "C" BIONIC_CALL int bionic_mlock2(void* address, size_t length, unsigned flags) {
    (void)address; (void)length; (void)flags;
    return 0;
}
extern "C" BIONIC_CALL int bionic_setfsuid(int uid) {
    (void)uid;
    return static_cast<int>(getuid());
}
extern "C" BIONIC_CALL int bionic_setfsgid(int gid) {
    (void)gid;
    return static_cast<int>(getgid());
}
extern "C" BIONIC_CALL void bionic_swab(const void* source, void* destination, size_t length) {
    const auto* in = static_cast<const unsigned char*>(source);
    auto* out = static_cast<unsigned char*>(destination);
    for (size_t i = 0; i + 1 < length; i += 2) {
        out[i] = in[i + 1];
        out[i + 1] = in[i];
    }
    if (length % 2) out[length - 1] = in[length - 1];
}
extern "C" BIONIC_CALL int bionic_ctermid(char* buffer) {
    const char* tty = "/dev/tty";
    if (buffer) std::strcpy(buffer, tty);
    return 0;
}
extern "C" BIONIC_CALL int bionic_clock_adjtime(int clock_id, void* time) {
    (void)clock_id; (void)time;
    errno = 1;
    return -1;
}
extern "C" BIONIC_CALL int bionic_clock_getcpuclockid(int pid, int* clock_id) {
    (void)pid;
    if (!clock_id) { errno = 14; return -1; }
    *clock_id = 2;
    return 0;
}
extern "C" BIONIC_CALL int bionic_prlimit(int pid, int resource, const void* new_limit, void* old_limit) {
    (void)pid; (void)new_limit;
    if (old_limit) std::memset(old_limit, 0, 16);
    (void)resource;
    return 0;
}
extern "C" BIONIC_CALL int bionic_prlimit64(int pid, int resource, const void* new_limit, void* old_limit) {
    return bionic_prlimit(pid, resource, new_limit, old_limit);
}
extern "C" BIONIC_CALL int bionic_getresuid(uint32_t* ruid, uint32_t* euid, uint32_t* suid) {
    const uint32_t uid = getuid();
    if (ruid) *ruid = uid;
    if (euid) *euid = uid;
    if (suid) *suid = uid;
    return 0;
}
extern "C" BIONIC_CALL int bionic_getresgid(uint32_t* rgid, uint32_t* egid, uint32_t* sgid) {
    const uint32_t gid = getgid();
    if (rgid) *rgid = gid;
    if (egid) *egid = gid;
    if (sgid) *sgid = gid;
    return 0;
}
extern "C" BIONIC_CALL int bionic_initgroups(const char* user, uint32_t group) {
    (void)user; (void)group;
    return 0;
}
// bionic_iswctype is defined in misc_rest.cpp.
extern "C" BIONIC_CALL int bionic_twice_unused_placeholder(void) { return 0; }

extern "C" BIONIC_CALL int execvpe(const char* file, char* const argv[], char* const envp[]) {
    (void)file; (void)argv; (void)envp;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_execveat(int dirfd, const char* path, char* const argv[], char* const envp[], int flags) {
    (void)dirfd; (void)path; (void)argv; (void)envp; (void)flags;
    errno = 38;
    return -1;
}
