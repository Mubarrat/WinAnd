#include <Windows.h>
#include <limits>
#include <map>
#include <mutex>
#include <new>

#include "libc/fcntl.h"
#include "libc/sys/mman.h"
#include "libc/vfs/mapping.h"
#include "libc/errno.h"

namespace {

struct OwnedHandle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~OwnedHandle() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
    }
};

struct Mapping {
    void* base;
    size_t length;
    bool section;
    bool copy;
    bool readable;
    bool writable;
    bool executable;
    bool flush;
    bionic::vfs::MappingRegion region;
};

std::mutex mapping_mutex;
std::map<uintptr_t, Mapping> mappings;

const SYSTEM_INFO& system_info() {
    static const SYSTEM_INFO info = [] {
        SYSTEM_INFO result{};
        GetSystemInfo(&result);
        return result;
    }();
    return info;
}

int fail(int error) {
    errno = error;
    return -1;
}

void* map_failure(int error) {
    fail(error);
    return MAP_FAILED;
}

int memory_error(DWORD error) {
    if (error == ERROR_INVALID_ADDRESS || error == ERROR_COMMITMENT_LIMIT) return 12;
    return bionic::vfs::errno_from_windows(error);
}

bool round_length(size_t length, size_t& rounded) {
    const size_t mask = system_info().dwPageSize - 1;
    if (!length || length > (std::numeric_limits<size_t>::max)() - mask) return false;
    rounded = (length + mask) & ~mask;
    return true;
}

DWORD page_protection(int protection, bool copy) {
    if (protection & PROT_EXEC) {
        if (protection & PROT_WRITE) return copy ? PAGE_EXECUTE_WRITECOPY : PAGE_EXECUTE_READWRITE;
        return protection & PROT_READ ? PAGE_EXECUTE_READ : PAGE_EXECUTE;
    }
    if (protection & PROT_WRITE) return copy ? PAGE_WRITECOPY : PAGE_READWRITE;
    return protection & PROT_READ ? PAGE_READONLY : PAGE_NOACCESS;
}

bool release(const Mapping& mapping) {
    if (mapping.section) return UnmapViewOfFile(mapping.base) != FALSE;
    return VirtualFree(mapping.base, 0, MEM_RELEASE) != FALSE;
}

const Mapping* containing(uintptr_t start, size_t length) {
    auto entry = mappings.upper_bound(start);
    if (entry == mappings.begin()) return nullptr;
    --entry;
    const size_t displacement = start - entry->first;
    if (displacement > entry->second.length || length > entry->second.length - displacement) {
        return nullptr;
    }
    return &entry->second;
}

} // namespace

std::vector<bionic::vfs::MappingRegion> bionic::vfs::mapping_regions() {
    std::lock_guard lock(mapping_mutex);
    std::vector<MappingRegion> regions;
    regions.reserve(mappings.size());
    for (const auto& [address, mapping] : mappings) regions.push_back(mapping.region);
    return regions;
}

void* mmap64(void* address, size_t length, int protection, int flags, int fd, int64_t offset) {
    constexpr int supported = MAP_SHARED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE;
    const bool anonymous = (flags & MAP_ANONYMOUS) != 0;
    const bool shared = (flags & MAP_SHARED) != 0;
    const bool fixed = (flags & MAP_FIXED_NOREPLACE) != 0;
    const auto requested = reinterpret_cast<uintptr_t>(address);
    const auto& sys = system_info();
    size_t rounded;
    if (!round_length(length, rounded) || (protection & ~(PROT_READ | PROT_WRITE | PROT_EXEC)) ||
        (flags & ~supported) || shared == ((flags & MAP_PRIVATE) != 0) ||
        offset < 0 || offset % sys.dwPageSize || (anonymous && offset != 0) ||
        (fixed && (!address || requested % sys.dwPageSize))) return map_failure(22);

    const bool section = !anonymous || shared;
    const bool copy = !anonymous && !shared;
    bool executable = !section || (protection & PROT_EXEC);
    bool readable = true;
    bool writable = true;
    bool ashmem = false;
    OwnedHandle file;
    OwnedHandle object;
    size_t prefix = 0;
    size_t view_length = rounded;
    uint64_t view_offset = 0;
    DWORD view_access = 0;
    bionic::vfs::MappingRegion region;
    region.shared = shared;
    region.offset = static_cast<uint64_t>(offset);
    if (section) {
        uint64_t object_size = rounded;
        if (!anonymous) {
            int open_flags = 0;
            int section_protection = 0;
            uint64_t section_size = 0;
            file.value = bionic::vfs::duplicate_mapping_file(fd, open_flags, section_size,
                section_protection, static_cast<uint64_t>(offset), rounded, protection,
                region.path);
            if (file.value == INVALID_HANDLE_VALUE) return MAP_FAILED;
            const int access = open_flags & O_ACCMODE;
            if (access == O_WRONLY) return map_failure(13);
            writable = copy || access == O_RDWR;
            ashmem = section_size != 0;
            if (ashmem) {
                readable = (section_protection & PROT_READ) != 0;
                writable = writable && (section_protection & PROT_WRITE);
                executable = (section_protection & PROT_EXEC) != 0;
            }
            if ((protection & PROT_WRITE) && !writable) return map_failure(13);
            uint64_t size = section_size;
            if (!ashmem) {
                LARGE_INTEGER file_size;
                if (!GetFileSizeEx(file.value, &file_size)) {
                    return map_failure(memory_error(GetLastError()));
                }
                size = static_cast<uint64_t>(file_size.QuadPart);
                BY_HANDLE_FILE_INFORMATION identity{};
                if (GetFileInformationByHandle(file.value, &identity)) {
                    region.device = identity.dwVolumeSerialNumber;
                    region.inode = (uint64_t{identity.nFileIndexHigh} << 32) | identity.nFileIndexLow;
                }
            }
            const auto start = static_cast<uint64_t>(offset);
            const auto last_page = (size + sys.dwPageSize - 1) & ~(uint64_t{sys.dwPageSize} - 1);
            if (start >= size || rounded > last_page - start) return map_failure(22);
            prefix = static_cast<size_t>(start % sys.dwAllocationGranularity);
            view_offset = start - prefix;
            const size_t available = static_cast<size_t>(size - start);
            view_length = (rounded < available ? rounded : available) + prefix;
            object_size = 0;
        }
        // A writable mapping object permits later mprotect calls even if the initial view is read-only.
        const int maximum = PROT_READ | (writable ? PROT_WRITE : 0) | (executable ? PROT_EXEC : 0);
        const DWORD maximum_page = copy ? (executable ? PAGE_EXECUTE_WRITECOPY : PAGE_WRITECOPY)
                                        : page_protection(maximum, false);
        if (ashmem) {
            object.value = file.value;
            file.value = INVALID_HANDLE_VALUE;
        } else {
            object.value = CreateFileMappingW(file.value, nullptr, maximum_page,
                static_cast<DWORD>(object_size >> 32), static_cast<DWORD>(object_size), nullptr);
        }
        if (!object.value) return map_failure(memory_error(GetLastError()));
        view_access = (copy ? FILE_MAP_COPY : writable ? FILE_MAP_WRITE : FILE_MAP_READ) |
                      (executable ? FILE_MAP_EXECUTE : 0);
    }

    std::lock_guard lock(mapping_mutex);
    const bool aligned_hint = address && requested >= prefix &&
                              (requested - prefix) % sys.dwAllocationGranularity == 0;
    if (fixed && !aligned_hint) return map_failure(22);
    auto allocate = [&](void* hint) -> void* {
        if (!section) {
            return VirtualAlloc(hint, rounded, MEM_RESERVE | MEM_COMMIT,
                                page_protection(protection, false));
        }
        return MapViewOfFileEx(object.value, view_access, static_cast<DWORD>(view_offset >> 32),
                               static_cast<DWORD>(view_offset), view_length, hint);
    };
    void* base = aligned_hint ? allocate(reinterpret_cast<void*>(requested - prefix)) : nullptr;
    if (!base && fixed) {
        const DWORD error = GetLastError();
        return map_failure(error == ERROR_INVALID_ADDRESS ? 17 : memory_error(error));
    }
    if (!base) base = allocate(nullptr);
    if (!base) return map_failure(memory_error(GetLastError()));
    void* result = static_cast<unsigned char*>(base) + prefix;
    region.start = reinterpret_cast<uintptr_t>(result);
    region.end = region.start + rounded;
    Mapping mapping{base, rounded, section, copy, readable, writable, executable,
                    !anonymous && !ashmem && shared, std::move(region)};
    if (section) {
        DWORD old;
        if ((prefix && !VirtualProtect(base, prefix, PAGE_NOACCESS, &old)) ||
            !VirtualProtect(result, rounded, page_protection(protection, copy), &old)) {
            const DWORD error = GetLastError();
            release(mapping);
            return map_failure(memory_error(error));
        }
    }
    try {
        mappings.emplace(reinterpret_cast<uintptr_t>(result), std::move(mapping));
    } catch (const std::bad_alloc&) {
        release(mapping);
        return map_failure(12);
    }
    return result;
}

void* mmap(void* address, size_t length, int protection, int flags, int fd, int64_t offset) {
    return mmap64(address, length, protection, flags, fd, offset);
}

int munmap(void* address, size_t length) {
    size_t rounded;
    const auto start = reinterpret_cast<uintptr_t>(address);
    if (start % system_info().dwPageSize || !round_length(length, rounded)) return fail(22);
    std::lock_guard lock(mapping_mutex);
    const auto entry = mappings.find(start);
    if (entry == mappings.end() || entry->second.length != rounded) return fail(22);
    if (!release(entry->second)) return fail(memory_error(GetLastError()));
    mappings.erase(entry);
    return 0;
}

int mprotect(void* address, size_t length, int protection) {
    const auto start = reinterpret_cast<uintptr_t>(address);
    if (start % system_info().dwPageSize || (protection & ~(PROT_READ | PROT_WRITE | PROT_EXEC))) {
        return fail(22);
    }
    if (length == 0) return 0;
    size_t rounded;
    if (!round_length(length, rounded)) return fail(12);
    std::lock_guard lock(mapping_mutex);
    const auto* mapping = containing(start, rounded);
    if (!mapping) return fail(12);
    if (((protection & PROT_READ) && !mapping->readable) ||
        ((protection & PROT_WRITE) && !mapping->writable) ||
        ((protection & PROT_EXEC) && !mapping->executable)) return fail(13);
    DWORD old;
    if (!VirtualProtect(address, rounded, page_protection(protection, mapping->copy), &old)) {
        return fail(memory_error(GetLastError()));
    }
    return 0;
}

int msync(void* address, size_t length, int flags) {
    const auto start = reinterpret_cast<uintptr_t>(address);
    if (start % system_info().dwPageSize || (flags & ~(MS_ASYNC | MS_SYNC | MS_INVALIDATE)) ||
        ((flags & MS_ASYNC) && (flags & MS_SYNC))) return fail(22);
    if (!length) return 0;
    size_t rounded;
    if (!round_length(length, rounded)) return fail(12);
    std::lock_guard lock(mapping_mutex);
    const auto* mapping = containing(start, rounded);
    if (!mapping) return fail(12);
    if (mapping->flush && (flags & MS_SYNC) && !FlushViewOfFile(address, length)) {
        return fail(memory_error(GetLastError()));
    }
    return 0;
}
