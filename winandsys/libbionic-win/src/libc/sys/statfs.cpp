#include "libc/vfs/volume.h"

#include <cstddef>

#include "libc/errno.h"

static_assert(sizeof(struct statfs) == 120 && alignof(struct statfs) == 8);
static_assert(sizeof(struct statfs64) == sizeof(struct statfs));
static_assert(offsetof(struct statfs, f_fsid) == 56);
static_assert(offsetof(struct statfs, f_spare) == 88);

namespace {

template<typename Result>
int convert_volume(int status, const bionic::vfs::Volume& volume, Result* result) {
    if (status) return status;
    const auto& info = volume.info;
    Result converted{};
    converted.f_type = volume.type;
    converted.f_bsize = info.f_bsize;
    converted.f_blocks = info.f_blocks;
    converted.f_bfree = info.f_bfree;
    converted.f_bavail = info.f_bavail;
    converted.f_files = info.f_files;
    converted.f_ffree = info.f_ffree;
    converted.f_fsid.__val[0] = static_cast<int>(static_cast<uint32_t>(info.f_fsid));
    converted.f_fsid.__val[1] = static_cast<int>(static_cast<uint32_t>(info.f_fsid >> 32));
    converted.f_namelen = info.f_namemax;
    converted.f_frsize = info.f_frsize;
    converted.f_flags = info.f_flag;
    *result = converted;
    return 0;
}

template<typename Result>
int path_status(const char* path, Result* result) {
    if (!result) {
        errno = 14;
        return -1;
    }
    bionic::vfs::Volume volume;
    const int status = bionic::vfs::volume_for_path(path, volume);
    return convert_volume(status, volume, result);
}

template<typename Result>
int fd_status(int fd, Result* result) {
    if (!result) {
        errno = 14;
        return -1;
    }
    bionic::vfs::Volume volume;
    const int status = bionic::vfs::volume_for_fd(fd, volume);
    return convert_volume(status, volume, result);
}

} // namespace

int statfs(const char* path, struct statfs* result) {
    return path_status(path, result);
}

int fstatfs(int fd, struct statfs* result) {
    return fd_status(fd, result);
}

int statfs64(const char* path, struct statfs64* result) {
    return path_status(path, result);
}

int fstatfs64(int fd, struct statfs64* result) {
    return fd_status(fd, result);
}
