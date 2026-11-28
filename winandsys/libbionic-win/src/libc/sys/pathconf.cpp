#include "libc/unistd.h"
#include "libc/vfs/volume.h"
#include "libc/errno.h"

namespace {

int64_t query(const bionic::vfs::Volume& volume, int name) {
    switch (name) {
    case _PC_FILESIZEBITS:
        if (volume.type == MSDOS_SUPER_MAGIC) return 32;
        if (volume.type == NTFS_SB_MAGIC || volume.type == EXFAT_SUPER_MAGIC ||
            volume.type == UDF_SUPER_MAGIC) return 64;
        return -1;
    case _PC_NAME_MAX: return volume.info.f_namemax;
    case _PC_PATH_MAX: return 4096;
    case _PC_PIPE_BUF: return 4096;
    case _PC_ALLOC_SIZE_MIN:
    case _PC_REC_XFER_ALIGN: return volume.info.f_frsize;
    case _PC_REC_MIN_XFER_SIZE: return volume.info.f_bsize;
    case _PC_CHOWN_RESTRICTED:
    case _PC_NO_TRUNC: return 1;
    default:
        if (name < _PC_FILESIZEBITS || name > _PC_SYNC_IO) errno = 22;
        return -1;
    }
}

} // namespace

int64_t pathconf(const char* path, int name) {
    bionic::vfs::Volume volume;
    return bionic::vfs::volume_for_path(path, volume) ? -1 : query(volume, name);
}

int64_t fpathconf(int fd, int name) {
    bionic::vfs::Volume volume;
    return bionic::vfs::volume_for_fd(fd, volume) ? -1 : query(volume, name);
}
