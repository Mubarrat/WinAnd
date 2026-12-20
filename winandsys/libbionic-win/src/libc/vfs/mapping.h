#pragma once

#include <Windows.h>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace bionic::vfs {

uint64_t descriptor_limit();

// A nonzero section_size identifies a special section-backed descriptor
// rather than a disk file. Returns a nonzero shared_object_id when the
// descriptor needs an explicit WinAnd identity (for example ashmem or binder);
// disk files use their stable volume/file identity.
HANDLE duplicate_mapping_file(int fd, int& flags, uint64_t& section_size,
                               int& section_protection, uint64_t& shared_object_id,
                               uint64_t offset, uint64_t length, int protection, std::string& path);
HANDLE open_ea_path(const char* path, DWORD access, bool nofollow);
HANDLE open_ea_descriptor(int fd, DWORD access);
int errno_from_windows(DWORD error);
bool defer_mapped_file_truncate(HANDLE file, int64_t length);

// Holds the mapping registry stable while a Bionic file mutation is performed.
// Published code backed by the file is withdrawn before the caller mutates it.
class MappedFileMutationGuard {
public:
    explicit MappedFileMutationGuard(HANDLE file) noexcept;
    ~MappedFileMutationGuard();
    MappedFileMutationGuard(const MappedFileMutationGuard&) = delete;
    MappedFileMutationGuard& operator=(const MappedFileMutationGuard&) = delete;

    explicit operator bool() const noexcept;
    int error() const noexcept;

private:
    std::unique_lock<std::mutex> lock_;
    int error_ = 0;
};

struct MappingRegion {
    uintptr_t start = 0;
    uintptr_t end = 0;
    uint64_t offset = 0;
    uint64_t device = 0;
    uint64_t inode = 0;
    bool shared = false;
    std::string path;
    uint64_t shared_object_id = 0;
};

std::vector<MappingRegion> mapping_regions();
int name_anonymous_mapping(uintptr_t start, size_t length, const char* name);

} // namespace bionic::vfs
