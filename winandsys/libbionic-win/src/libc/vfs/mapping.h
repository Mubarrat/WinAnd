#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace bionic::vfs {

uint64_t descriptor_limit();

// A nonzero section_size identifies an ashmem section rather than a disk file.
HANDLE duplicate_mapping_file(int fd, int& flags, uint64_t& section_size, int& section_protection,
                               uint64_t offset, uint64_t length, int protection, std::string& path);
HANDLE open_ea_path(const char* path, DWORD access, bool nofollow);
HANDLE open_ea_descriptor(int fd, DWORD access);
int errno_from_windows(DWORD error);
bool defer_mapped_file_truncate(HANDLE file, int64_t length);

struct MappingRegion {
    uintptr_t start = 0;
    uintptr_t end = 0;
    uint64_t offset = 0;
    uint64_t device = 0;
    uint64_t inode = 0;
    bool shared = false;
    std::string path;
};

std::vector<MappingRegion> mapping_regions();
int name_anonymous_mapping(uintptr_t start, size_t length, const char* name);

} // namespace bionic::vfs
