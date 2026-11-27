#pragma once

#include <Windows.h>
#include "libc/sys/statvfs.h"
#include "libc/sys/vfs.h"

namespace bionic::vfs {

// Returns a guest errno value, or zero on success.
struct Volume {
    struct statvfs info{};
    uint64_t type = 0;
};

int query_volume(HANDLE handle, Volume& result);
int volume_for_path(const char* path, Volume& result);
int volume_for_fd(int fd, Volume& result);

} // namespace bionic::vfs
