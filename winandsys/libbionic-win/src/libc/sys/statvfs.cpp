#include "libc/vfs/volume.h"
#include "libc/vfs/mapping.h"

#include <cstddef>
#include <cstring>
#include <cwchar>

#include "libc/errno.h"

static_assert(sizeof(struct statvfs) == 112 && alignof(struct statvfs) == 8);
static_assert(sizeof(struct statvfs64) == sizeof(struct statvfs));
static_assert(offsetof(struct statvfs, f_namemax) == 80);
static_assert(offsetof(struct statvfs, __f_reserved) == 88);

namespace bionic::vfs {

int query_volume(HANDLE handle, Volume& volume) {
    if (GetFileType(handle) != FILE_TYPE_DISK) return 22;
    wchar_t path[32768];
    const DWORD length = GetFinalPathNameByHandleW(handle, path, 32768,
                                                   FILE_NAME_OPENED | VOLUME_NAME_DOS);
    if (!length) return errno_from_windows(GetLastError());
    if (length >= 32768) return 36;
    wchar_t root[32768];
    if (!GetVolumePathNameW(path, root, 32768)) return errno_from_windows(GetLastError());
    DWORD sectors = 0, bytes_per_sector = 0, free_clusters = 0, total_clusters = 0;
    if (!GetDiskFreeSpaceW(root, &sectors, &bytes_per_sector, &free_clusters, &total_clusters)) {
        return errno_from_windows(GetLastError());
    }
    const uint64_t block_size = uint64_t{sectors} * bytes_per_sector;
    if (!block_size) return 5;
    ULARGE_INTEGER available{}, total{}, free{};
    if (!GetDiskFreeSpaceExW(root, &available, &total, &free)) {
        return errno_from_windows(GetLastError());
    }
    DWORD serial = 0, maximum_name = 0, flags = 0;
    wchar_t filesystem[64]{};
    if (!GetVolumeInformationByHandleW(handle, nullptr, 0, &serial, &maximum_name, &flags,
                                       filesystem, 64)) {
        return errno_from_windows(GetLastError());
    }
    if (_wcsicmp(filesystem, L"NTFS") == 0) volume.type = NTFS_SB_MAGIC;
    else if (_wcsicmp(filesystem, L"exFAT") == 0) volume.type = EXFAT_SUPER_MAGIC;
    else if (_wcsicmp(filesystem, L"FAT32") == 0 || _wcsicmp(filesystem, L"FAT") == 0) {
        volume.type = MSDOS_SUPER_MAGIC;
    } else if (_wcsicmp(filesystem, L"UDF") == 0) volume.type = UDF_SUPER_MAGIC;
    auto& result = volume.info;
    result.f_bsize = result.f_frsize = block_size;
    result.f_blocks = total.QuadPart / block_size;
    result.f_bfree = free.QuadPart / block_size;
    result.f_bavail = available.QuadPart / block_size;
    result.f_fsid = serial;
    result.f_namemax = maximum_name;
    result.f_flag = ST_NOSUID | ((flags & FILE_READ_ONLY_VOLUME) ? ST_RDONLY : 0);
    return 0;
}

} // namespace bionic::vfs

int statvfs(const char* path, struct statvfs* result) {
    if (!result) {
        errno = 14;
        return -1;
    }
    bionic::vfs::Volume volume;
    const int status = bionic::vfs::volume_for_path(path, volume);
    if (!status) *result = volume.info;
    return status;
}

int fstatvfs(int fd, struct statvfs* result) {
    if (!result) {
        errno = 14;
        return -1;
    }
    bionic::vfs::Volume volume;
    const int status = bionic::vfs::volume_for_fd(fd, volume);
    if (!status) *result = volume.info;
    return status;
}

int statvfs64(const char* path, struct statvfs64* result) {
    if (!result) {
        errno = 14;
        return -1;
    }
    struct statvfs info;
    const int status = statvfs(path, &info);
    if (!status) std::memcpy(result, &info, sizeof(info));
    return status;
}

int fstatvfs64(int fd, struct statvfs64* result) {
    if (!result) {
        errno = 14;
        return -1;
    }
    struct statvfs info;
    const int status = fstatvfs(fd, &info);
    if (!status) std::memcpy(result, &info, sizeof(info));
    return status;
}
