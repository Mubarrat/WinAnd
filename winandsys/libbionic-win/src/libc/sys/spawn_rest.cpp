#include "libc/errno.h"
#include "libc/sched.h"
#include "libc/signal.h"

#include <cstring>
#include <new>
#include <string>
#include <vector>

struct SpawnAttr {
    short flags = 0;
    int pgid = 0;
    struct sched_param schedparam{0};
    int policy = 0;
    bionic_sigset_t sigmask{0};
    bionic_sigset_t sigdefault{0};
};

struct FileAction {
    enum Kind { Open, CloseFd, Dup2, Chdir, Fchdir } kind;
    int fd = -1;
    int newfd = -1;
    std::string path;
    int flags = 0;
    uint32_t mode = 0;
};

struct FileActions {
    std::vector<FileAction> actions;
};

namespace {
using AttrPtr = SpawnAttr*;
using ActionsPtr = FileActions*;
constexpr int kInvalid = 22;
}

extern "C" BIONIC_CALL int bionic_posix_spawnattr_init(SpawnAttr** attr) {
    if (!attr) { errno = 22; return 22; }
    *attr = new (std::nothrow) SpawnAttr{};
    return *attr ? 0 : 12;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_destroy(SpawnAttr** attr) {
    if (!attr || !*attr) return 22;
    delete *attr;
    *attr = nullptr;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_getflags(const SpawnAttr* attr, short* flags) {
    if (!attr || !flags) return 22;
    *flags = attr->flags;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_setflags(SpawnAttr* attr, short flags) {
    if (!attr) return 22;
    attr->flags = flags;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_getpgroup(const SpawnAttr* attr, int* pgid) {
    if (!attr || !pgid) return 22;
    *pgid = attr->pgid;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_setpgroup(SpawnAttr* attr, int pgid) {
    if (!attr) return 22;
    attr->pgid = pgid;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_getschedparam(const SpawnAttr* attr, sched_param* param) {
    if (!attr || !param) return 22;
    *param = attr->schedparam;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_setschedparam(SpawnAttr* attr, const sched_param* param) {
    if (!attr || !param) return 22;
    attr->schedparam = *param;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_getschedpolicy(const SpawnAttr* attr, int* policy) {
    if (!attr || !policy) return 22;
    *policy = attr->policy;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_setschedpolicy(SpawnAttr* attr, int policy) {
    if (!attr) return 22;
    attr->policy = policy;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_getsigmask(const SpawnAttr* attr, bionic_sigset_t* mask) {
    if (!attr || !mask) return 22;
    *mask = attr->sigmask;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_setsigmask(SpawnAttr* attr, const bionic_sigset_t* mask) {
    if (!attr || !mask) return 22;
    attr->sigmask = *mask;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_getsigmask64(const SpawnAttr* attr, bionic_sigset64_t* mask) {
    return bionic_posix_spawnattr_getsigmask(attr, reinterpret_cast<bionic_sigset_t*>(mask));
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_setsigmask64(SpawnAttr* attr, const bionic_sigset64_t* mask) {
    return bionic_posix_spawnattr_setsigmask(attr, reinterpret_cast<const bionic_sigset_t*>(mask));
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_getsigdefault(const SpawnAttr* attr, bionic_sigset_t* mask) {
    if (!attr || !mask) return 22;
    *mask = attr->sigdefault;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_setsigdefault(SpawnAttr* attr, const bionic_sigset_t* mask) {
    if (!attr || !mask) return 22;
    attr->sigdefault = *mask;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_getsigdefault64(const SpawnAttr* attr, bionic_sigset64_t* mask) {
    return bionic_posix_spawnattr_getsigdefault(attr, reinterpret_cast<bionic_sigset_t*>(mask));
}
extern "C" BIONIC_CALL int bionic_posix_spawnattr_setsigdefault64(SpawnAttr* attr, const bionic_sigset64_t* mask) {
    return bionic_posix_spawnattr_setsigdefault(attr, reinterpret_cast<const bionic_sigset_t*>(mask));
}

extern "C" BIONIC_CALL int bionic_posix_spawn_file_actions_init(FileActions** actions) {
    if (!actions) return 22;
    *actions = new (std::nothrow) FileActions{};
    return *actions ? 0 : 12;
}
extern "C" BIONIC_CALL int bionic_posix_spawn_file_actions_destroy(FileActions** actions) {
    if (!actions || !*actions) return 22;
    delete *actions;
    *actions = nullptr;
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawn_file_actions_addclose(FileActions* actions, int fd) {
    if (!actions) return 22;
    actions->actions.push_back({FileAction::CloseFd, fd, -1, {}, 0, 0});
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawn_file_actions_adddup2(FileActions* actions, int fd, int newfd) {
    if (!actions) return 22;
    actions->actions.push_back({FileAction::Dup2, fd, newfd, {}, 0, 0});
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawn_file_actions_addopen(FileActions* actions, int fd, const char* path, int flags, uint32_t mode) {
    if (!actions || !path) return 22;
    actions->actions.push_back({FileAction::Open, fd, -1, path, flags, mode});
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawn_file_actions_addchdir_np(FileActions* actions, const char* path) {
    if (!actions || !path) return 22;
    actions->actions.push_back({FileAction::Chdir, -1, -1, path, 0, 0});
    return 0;
}
extern "C" BIONIC_CALL int bionic_posix_spawn_file_actions_addfchdir_np(FileActions* actions, int fd) {
    if (!actions) return 22;
    actions->actions.push_back({FileAction::Fchdir, fd, -1, {}, 0, 0});
    return 0;
}

extern "C" BIONIC_CALL int bionic_posix_spawn(int* pid, const char* path, const FileActions* actions,
                                               const SpawnAttr* attr, char* const* argv, char* const* envp) {
    (void)actions; (void)attr; (void)argv; (void)envp;
    if (!path) return 22;
    if (pid) *pid = 0;
    // No guest exec backend yet (same honesty boundary as allowExec).
    return 38;
}
extern "C" BIONIC_CALL int bionic_posix_spawnp(int* pid, const char* file, const FileActions* actions,
                                                const SpawnAttr* attr, char* const* argv, char* const* envp) {
    return bionic_posix_spawn(pid, file, actions, attr, argv, envp);
}
