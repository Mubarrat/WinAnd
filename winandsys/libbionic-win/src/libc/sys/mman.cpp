#include <Windows.h>
#include <Psapi.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <memory>
#include <new>
#include <utility>
#include <vector>

#include "libc/fcntl.h"
#include "libc/sys/mman.h"
#include "libc/vfs/mapping.h"
#include "libc/errno.h"
#include "winand/mapped_image.h"

namespace {

struct OwnedHandle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~OwnedHandle() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
    }
};

struct SealedProtection {
    void* address;
    size_t length;
    DWORD original;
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
    // WUGE executable-memory generation: bumped whenever this mapping's
    // executable content may have changed (publish via mmap/mprotect,
    // unpublish, remap, or MADV_DONTNEED zero-fill). A translated block is
    // valid only while the generation it was emitted against still matches.
    // 0 means "not executable / no generation". Publication state is tracked
    // separately because invalidated code retains a generation while withheld.
    uint64_t exec_generation = 0;
    // False while a producer is rewriting a code object after invalidation.
    // Readers may query a code identity only after a later publish succeeds.
    bool jit_published = false;
    // WinAnd-owned WUGE object identity and byte offset. Shared file-backed
    // views reuse one identity; anonymous and private mappings are independent.
    uint64_t jit_backing_object = 0;
    uint64_t jit_backing_offset = 0;
    std::vector<SealedProtection> sealed_write_ranges;
    bionic::vfs::MappingRegion region;
    HANDLE truncate_file = INVALID_HANDLE_VALUE;
    std::shared_ptr<struct SectionView> shared_view;
};

struct PublishedCodeRange {
    uint64_t begin;
    uint64_t end;
    uint64_t generation;
};

struct SectionView {
    explicit SectionView(void* value) : base(value) {}
    ~SectionView() { if (base) UnmapViewOfFile(base); }
    void* base;
};

std::mutex mapping_mutex;
std::map<uintptr_t, Mapping> mappings;
std::map<uint64_t, std::vector<PublishedCodeRange>> published_code_ranges;
std::map<const void*, std::vector<bionic::vfs::MappingRegion>> loaded_images;
std::map<std::pair<uint64_t, uint64_t>, int64_t> deferred_file_truncates;
using GuestJitTranslator = int (*)(void*, void*, size_t);
std::atomic<GuestJitTranslator> guest_jit_translator{nullptr};

bool currently_executable(uintptr_t start, size_t length);
uint64_t publish_guest_code_locked(Mapping& mapping, uintptr_t start, size_t length,
                                   bool require_executable, bool apply_final_protection,
                                   DWORD final_protection);

// WUGE: process-wide monotonic source for executable generations. Every
// publish/unpublish takes the next value, so a stale translation can never
// accidentally match a later generation of the same or an unrelated range.
std::atomic<uint64_t> next_exec_generation{1};
std::atomic<uint64_t> next_guest_memory_object{1};

void assign_guest_memory_identity(Mapping& mapping) {
    // Shared file views of the same Windows file object share a WinAnd-owned
    // identity. MAP_PRIVATE views and anonymous mappings receive independent
    // identities because writes to them do not modify their backing aliases.
    if (mapping.region.shared && (mapping.region.device || mapping.region.inode)) {
        for (const auto& [base, existing] : mappings) {
            (void)base;
            if (existing.region.shared && existing.region.device == mapping.region.device &&
                existing.region.inode == mapping.region.inode) {
                mapping.jit_backing_object = existing.jit_backing_object;
                break;
            }
        }
        if (!mapping.jit_backing_object)
            mapping.jit_backing_object =
                next_guest_memory_object.fetch_add(1, std::memory_order_relaxed);
    } else {
        mapping.jit_backing_object =
            next_guest_memory_object.fetch_add(1, std::memory_order_relaxed);
    }
    mapping.jit_backing_offset = mapping.region.offset;
}

void bump_exec_generation(Mapping& mapping) {
    if (!mapping.executable) return;
    if (mapping.jit_backing_object)
        published_code_ranges.erase(mapping.jit_backing_object);
    const uint64_t generation =
        next_exec_generation.fetch_add(1, std::memory_order_relaxed);
    mapping.exec_generation = generation;
    if (!mapping.jit_backing_object) return;
    for (auto& [base, alias] : mappings) {
        (void)base;
        if (alias.executable &&
            alias.jit_backing_object == mapping.jit_backing_object) {
            alias.exec_generation = generation;
            alias.jit_published = mapping.jit_published;
        }
    }
}

uint64_t bump_object_exec_generation(uint64_t object_id, bool published) {
    if (!object_id) return 0;
    if (!published) published_code_ranges.erase(object_id);
    const uint64_t generation =
        next_exec_generation.fetch_add(1, std::memory_order_relaxed);
    for (auto& [base, mapping] : mappings) {
        (void)base;
        if (mapping.executable && mapping.jit_backing_object == object_id) {
            mapping.exec_generation = generation;
            mapping.jit_published = published;
        }
    }
    return generation;
}

bool protection_is_writable(DWORD protection) {
    switch (protection & 0xff) {
        case PAGE_READWRITE:
        case PAGE_WRITECOPY:
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY:
            return true;
        default:
            return false;
    }
}

DWORD readonly_protection(DWORD protection) {
    DWORD result = protection & ~DWORD{0xff};
    switch (protection & 0xff) {
        case PAGE_READWRITE:
        case PAGE_WRITECOPY:
            return result | PAGE_READONLY;
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY:
            return result | PAGE_EXECUTE_READ;
        default:
            return protection;
    }
}

bool restore_sealed_writes(Mapping& mapping) {
    bool restored = true;
    for (auto it = mapping.sealed_write_ranges.begin();
         it != mapping.sealed_write_ranges.end();) {
        DWORD ignored = 0;
        if (VirtualProtect(it->address, it->length, it->original, &ignored)) {
            it = mapping.sealed_write_ranges.erase(it);
        } else {
            restored = false;
            ++it;
        }
    }
    return restored;
}

bool seal_object_writable_aliases(uint64_t object_id) {
    try {
        for (auto& [base, mapping] : mappings) {
            (void)base;
            if (mapping.jit_backing_object != object_id) continue;
            const auto start = static_cast<uintptr_t>(mapping.region.start);
            const auto end = start + mapping.length;
            for (auto cursor = start; cursor < end;) {
                MEMORY_BASIC_INFORMATION info{};
                if (!VirtualQuery(reinterpret_cast<void*>(cursor), &info, sizeof(info)) ||
                    info.State != MEM_COMMIT)
                    goto rollback;
                const auto info_start = reinterpret_cast<uintptr_t>(info.BaseAddress);
                const auto info_end = info_start + info.RegionSize;
                if (info_end <= cursor) goto rollback;
                const auto segment_end = std::min(info_end, end);
                if (protection_is_writable(info.Protect)) {
                    const size_t segment_length = segment_end - cursor;
                    mapping.sealed_write_ranges.push_back({
                        reinterpret_cast<void*>(cursor), segment_length, info.Protect});
                    DWORD ignored = 0;
                    if (!VirtualProtect(reinterpret_cast<void*>(cursor), segment_length,
                                        readonly_protection(info.Protect), &ignored))
                        goto rollback;
                }
                cursor = segment_end;
            }
        }
        return true;
    } catch (const std::bad_alloc&) {
    }

rollback:
    for (auto& [base, mapping] : mappings) {
        (void)base;
        if (mapping.jit_backing_object == object_id)
            (void)restore_sealed_writes(mapping);
    }
    return false;
}

bool restore_object_writable_aliases(uint64_t object_id) {
    bool restored = true;
    for (auto& [base, mapping] : mappings) {
        (void)base;
        if (mapping.jit_backing_object == object_id && !restore_sealed_writes(mapping))
            restored = false;
    }
    return restored;
}

bool object_is_published(uint64_t object_id) {
    for (const auto& [base, mapping] : mappings) {
        (void)base;
        if (mapping.jit_backing_object == object_id && mapping.executable &&
            mapping.jit_published)
            return true;
    }
    return false;
}

bool object_range_is_published(uint64_t object_id, uint64_t begin, uint64_t length,
                               uint64_t generation) {
    if (!object_id || !length || length > (std::numeric_limits<uint64_t>::max)() - begin)
        return false;
    const auto ranges = published_code_ranges.find(object_id);
    if (ranges == published_code_ranges.end()) return false;
    const uint64_t end = begin + length;
    return std::ranges::any_of(ranges->second, [&](const PublishedCodeRange& range) {
        return range.generation == generation && begin >= range.begin && end <= range.end;
    });
}

void discard_unmapped_code_object_ranges(uint64_t object_id) {
    if (!object_id) return;
    const bool still_mapped = std::ranges::any_of(mappings, [&](const auto& entry) {
        return entry.second.jit_backing_object == object_id;
    });
    if (!still_mapped) published_code_ranges.erase(object_id);
}

void initialize_exec_generation(Mapping& mapping) {
    if (!mapping.executable) return;
    if (mapping.jit_backing_object) {
        for (const auto& [base, existing] : mappings) {
            (void)base;
            if (existing.executable &&
                existing.jit_backing_object == mapping.jit_backing_object &&
                existing.exec_generation) {
                mapping.exec_generation = existing.exec_generation;
                mapping.jit_published = existing.jit_published;
                return;
            }
        }
    }
    mapping.exec_generation =
        next_exec_generation.fetch_add(1, std::memory_order_relaxed);
    // An executable mapping has an identity and generation, but that alone
    // does not mean its bytes have passed through WUGE translation. Only an
    // explicit successful publication may make a new generation queryable.
    mapping.jit_published = false;
}

uint64_t exec_generation_locked(uintptr_t address) {
    // Caller holds mapping_mutex. Returns the generation of the executable
    // mapping containing `address`, or 0 when no executable mapping covers it.
    auto it = mappings.upper_bound(address);
    if (it == mappings.begin()) return 0;
    --it;
    const Mapping& mapping = it->second;
    if (!mapping.executable) return 0;
    if (address < it->first || address - it->first >= mapping.length) return 0;
    return mapping.exec_generation;
}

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

bool protect_current_stack_reserve(void* address, size_t length, int protection) {
    if (protection != PROT_NONE && protection != (PROT_READ | PROT_WRITE)) return false;
    MEMORY_BASIC_INFORMATION current{}, target{};
    if (!VirtualQuery(&current, &current, sizeof(current)) ||
        !VirtualQuery(address, &target, sizeof(target)) ||
        target.AllocationBase != current.AllocationBase || !target.AllocationBase ||
        (target.Protect & PAGE_GUARD)) return false;

    const auto start = reinterpret_cast<uintptr_t>(address);
    const auto region_end = reinterpret_cast<uintptr_t>(target.BaseAddress) + target.RegionSize;
    if (length > region_end - start) return false;

    // Only touch pages below the native growth guard. Windows continues to
    // manage the live stack and its guard as the thread uses more room.
    const auto current_page = reinterpret_cast<uintptr_t>(current.BaseAddress);
    for (auto cursor = region_end; cursor < current_page;) {
        MEMORY_BASIC_INFORMATION next{};
        if (!VirtualQuery(reinterpret_cast<void*>(cursor), &next, sizeof(next)) ||
            next.AllocationBase != current.AllocationBase) break;
        if (next.Protect & PAGE_GUARD) {
            const DWORD access = page_protection(protection, false);
            if (target.State == MEM_RESERVE)
                return VirtualAlloc(address, length, MEM_COMMIT, access) != nullptr;
            DWORD previous;
            return target.State == MEM_COMMIT && VirtualProtect(address, length, access, &previous);
        }
        cursor = reinterpret_cast<uintptr_t>(next.BaseAddress) + next.RegionSize;
    }
    return false;
}

bool release(const Mapping& mapping) {
    if (mapping.section) return mapping.shared_view || UnmapViewOfFile(mapping.base) != FALSE;
    return VirtualFree(mapping.base, 0, MEM_RELEASE) != FALSE;
}

void close_mapping_file(const Mapping& mapping) {
    if (mapping.truncate_file && mapping.truncate_file != INVALID_HANDLE_VALUE)
        CloseHandle(mapping.truncate_file);
}

void apply_deferred_file_truncate(const Mapping& mapping) {
    const auto key = std::pair{mapping.region.device, mapping.region.inode};
    if (key.first == 0 || key.second == 0 || mapping.truncate_file == INVALID_HANDLE_VALUE)
        return;
    for (const auto& [address, active] : mappings) {
        static_cast<void>(address);
        if (active.region.device == key.first && active.region.inode == key.second)
            return;
    }
    const auto pending = deferred_file_truncates.find(key);
    if (pending == deferred_file_truncates.end()) return;
    FILE_END_OF_FILE_INFO target{};
    target.EndOfFile.QuadPart = pending->second;
    if (SetFileInformationByHandle(mapping.truncate_file, FileEndOfFileInfo,
                                   &target, sizeof(target)))
        deferred_file_truncates.erase(pending);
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
    for (const auto& [base, image] : loaded_images)
        regions.insert(regions.end(), image.begin(), image.end());
    std::ranges::sort(regions, {}, &MappingRegion::start);
    return regions;
}

int bionic::vfs::name_anonymous_mapping(uintptr_t start, size_t length, const char* name) {
    size_t rounded;
    if (start % system_info().dwPageSize || !round_length(length, rounded))
        return fail(22);
    try {
        std::string label;
        if (name) {
            for (size_t index = 0; name[index]; ++index) {
                if (index >= 79 || name[index] < ' ' || name[index] > '~' ||
                    std::strchr("\\`$[]", name[index])) return fail(22);
            }
            label = std::string("[anon:") + name + "]";
        }
        std::lock_guard lock(mapping_mutex);
        const auto entry = mappings.find(start);
        if (entry == mappings.end() || entry->second.length != rounded)
            return fail(containing(start, rounded) ? 95 : 12);
        if (entry->second.section) return fail(9);
        entry->second.region.path = std::move(label);
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int winand_register_image(const void* base, const char* path,
                          const winand_image_segment* segments, size_t count) {
    try {
        std::vector<bionic::vfs::MappingRegion> regions;
        regions.reserve(count);
        for (size_t index = 0; index < count; ++index) {
            const auto& segment = segments[index];
            regions.push_back({segment.start, segment.end, segment.offset, 0, 0, false, path});
        }
        std::lock_guard lock(mapping_mutex);
        return loaded_images.try_emplace(base, std::move(regions)).second ? 0 : -1;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

void winand_unregister_image(const void* base) {
    std::lock_guard lock(mapping_mutex);
    loaded_images.erase(base);
}

void* mmap64(void* address, size_t length, int protection, int flags, int fd, int64_t offset) {
    constexpr int map_noreserve = 0x4000;
    constexpr int map_32bit = 0x40;
    constexpr int supported = MAP_SHARED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED |
                              MAP_FIXED_NOREPLACE | map_noreserve | map_32bit;
    const bool anonymous = (flags & MAP_ANONYMOUS) != 0;
    const bool shared = (flags & MAP_SHARED) != 0;
    const bool fixed = (flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)) != 0;
    const bool no_replace = (flags & MAP_FIXED_NOREPLACE) != 0;
    const auto requested = reinterpret_cast<uintptr_t>(address);
    const auto& sys = system_info();
    size_t rounded;
    if (!round_length(length, rounded) || (protection & ~(PROT_READ | PROT_WRITE | PROT_EXEC)) ||
        (flags & ~supported) || (flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)) ==
            (MAP_FIXED | MAP_FIXED_NOREPLACE) || shared == ((flags & MAP_PRIVATE) != 0) ||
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
    uint64_t file_bytes_available = 0;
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
            BY_HANDLE_FILE_INFORMATION identity{};
            if (GetFileInformationByHandle(file.value, &identity)) {
                region.device = identity.dwVolumeSerialNumber;
                region.inode = (uint64_t{identity.nFileIndexHigh} << 32) | identity.nFileIndexLow;
            }
            const int access = open_flags & O_ACCMODE;
            if (access == O_WRONLY) return map_failure(13);
            writable = copy || access == O_RDWR;
            ashmem = section_size != 0;
            if (ashmem) {
                readable = (section_protection & PROT_READ) != 0;
                writable = writable && (section_protection & PROT_WRITE);
                executable = (section_protection & PROT_EXEC) != 0;
            } else if (section_protection & PROT_EXEC) {
                // memfd is used by ART for dual-view JIT code. Create each
                // section with execute rights so separate writable and RX
                // views of the same backing file can coexist.
                executable = true;
            }
            if ((protection & PROT_WRITE) && !writable) return map_failure(13);
            uint64_t size = section_size;
            if (!ashmem) {
                LARGE_INTEGER file_size;
                if (!GetFileSizeEx(file.value, &file_size)) {
                    return map_failure(memory_error(GetLastError()));
                }
                size = static_cast<uint64_t>(file_size.QuadPart);
            }
            const auto start = static_cast<uint64_t>(offset);
            const auto last_page = (size + sys.dwPageSize - 1) & ~(uint64_t{sys.dwPageSize} - 1);
            if (start >= size || rounded > last_page - start) return map_failure(22);
            file_bytes_available = size - start;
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
    const Mapping* reservation = fixed && !no_replace ? containing(requested, rounded) : nullptr;
    const bool aligned_hint = address && requested >= prefix &&
                              (requested - prefix) % sys.dwAllocationGranularity == 0;
    const bool inside_private_reservation = reservation && !reservation->section &&
        reinterpret_cast<uintptr_t>(reservation->base) <= requested &&
        requested + rounded >= requested &&
        requested + rounded <= reinterpret_cast<uintptr_t>(reservation->base) + reservation->length;
    if (fixed && !aligned_hint && !inside_private_reservation) {
        char trace[2]{};
        if (GetEnvironmentVariableA("WINAND_AOT_TRACE_EXCEPTIONS", trace,
                                    static_cast<DWORD>(sizeof(trace))) == 1 && trace[0] == '1') {
            char message[320]{};
            const int count = std::snprintf(message, sizeof(message),
                "fixed mmap alignment rejected: addr=%p len=%llu prefix=%zu allocation_granularity=%lu reservation=%p section=%u\r\n",
                address, static_cast<unsigned long long>(rounded), prefix,
                sys.dwAllocationGranularity, static_cast<const void*>(reservation),
                reservation ? static_cast<unsigned>(reservation->section) : 0u);
            DWORD written = 0;
            const HANDLE output = GetStdHandle(STD_ERROR_HANDLE);
            if (count > 0 && output && output != INVALID_HANDLE_VALUE)
                WriteFile(output, message, static_cast<DWORD>(count), &written, nullptr);
        }
        return map_failure(22);
    }

    // ART reserves an OAT ELF address range as anonymous PROT_NONE memory,
    // then replaces page-aligned portions with MAP_PRIVATE | MAP_FIXED file
    // mappings. Windows section views require 64 KiB allocation-granularity
    // addresses, while Android ELF segments may be 16 KiB aligned. Materialize
    // this private view inside WinAnd's existing reservation instead: the
    // reservation retains ownership and the private bytes are copied from a
    // temporary read-only section view. MAP_SHARED replacement needs different
    // writeback semantics and is deliberately not routed through this path.
    if (inside_private_reservation) {
        if (shared) return map_failure(95);
        for (auto cursor = requested; cursor < requested + rounded;) {
            MEMORY_BASIC_INFORMATION memory{};
            if (!VirtualQuery(reinterpret_cast<void*>(cursor), &memory, sizeof(memory)) ||
                memory.AllocationBase != reservation->base ||
                (memory.State != MEM_COMMIT && memory.State != MEM_RESERVE))
                return map_failure(12);
            cursor = std::min(requested + rounded,
                reinterpret_cast<uintptr_t>(memory.BaseAddress) + memory.RegionSize);
        }

        DWORD old_protection = 0;
        if (!VirtualProtect(address, rounded, PAGE_READWRITE, &old_protection))
            return map_failure(memory_error(GetLastError()));
        std::memset(address, 0, rounded);
        if (!anonymous) {
            const auto length = static_cast<SIZE_T>(
                std::min<uint64_t>(rounded, file_bytes_available));
            void* source = MapViewOfFile(object.value, FILE_MAP_READ,
                static_cast<DWORD>(view_offset >> 32), static_cast<DWORD>(view_offset), view_length);
            if (!source) {
                const DWORD error = GetLastError();
                DWORD ignored = 0;
                VirtualProtect(address, rounded, old_protection, &ignored);
                return map_failure(memory_error(error));
            }
            std::memcpy(address, static_cast<const unsigned char*>(source) + prefix, length);
            UnmapViewOfFile(source);
        }
        DWORD ignored = 0;
        if (!VirtualProtect(address, rounded, page_protection(protection, false), &ignored)) {
            const DWORD error = GetLastError();
            VirtualProtect(address, rounded, old_protection, &ignored);
            return map_failure(memory_error(error));
        }
        if ((protection & PROT_EXEC) && !FlushInstructionCache(GetCurrentProcess(), address, rounded))
            return map_failure(memory_error(GetLastError()));
        return address;
    }

    // ART first maps the complete JIT memfd read-only, then replaces its tail
    // with an RX mapping of the same file offsets. MapViewOfFileEx cannot
    // overlap an existing view, so model this same-file tail replacement as
    // a protection change and split the guest mapping metadata. Both logical
    // mappings retain ownership of the original Win32 section view.
    if (fixed && !no_replace && shared && reservation && reservation->section &&
        reservation->shared_view && reservation->region.shared &&
        reservation->region.path.starts_with("/memfd:") &&
        reservation->base == reinterpret_cast<void*>(reservation->region.start) &&
        reservation->region.device == region.device &&
        reservation->region.inode == region.inode &&
        requested > reservation->region.start &&
        requested + rounded == reservation->region.end &&
        static_cast<uint64_t>(offset) == reservation->region.offset +
            (requested - reservation->region.start)) {
        auto existing = mappings.find(reservation->region.start);
        if (existing == mappings.end() || !existing->second.sealed_write_ranges.empty() ||
            existing->second.length != reservation->region.end -
                reservation->region.start || !executable)
            return map_failure(22);

        DWORD old_protection = 0;
        if (!VirtualProtect(address, rounded, PAGE_EXECUTE_READ, &old_protection))
            return map_failure(memory_error(GetLastError()));
        if (!FlushInstructionCache(GetCurrentProcess(), address, rounded)) {
            const DWORD error = GetLastError();
            VirtualProtect(address, rounded, old_protection, &old_protection);
            return map_failure(memory_error(error));
        }

        Mapping tail = existing->second;
        tail.length = rounded;
        tail.readable = (protection & PROT_READ) != 0;
        tail.writable = writable;
        tail.executable = true;
        tail.region.start = requested;
        tail.region.end = requested + rounded;
        tail.region.offset = static_cast<uint64_t>(offset);
        tail.jit_backing_offset = static_cast<uint64_t>(offset);
        tail.truncate_file = INVALID_HANDLE_VALUE;
        auto tail_entry = mappings.end();
        bool inserted = false;
        try {
            auto result = mappings.emplace(requested, std::move(tail));
            tail_entry = result.first;
            inserted = result.second;
            if (!inserted) {
                VirtualProtect(address, rounded, old_protection, &old_protection);
                return map_failure(12);
            }
        } catch (const std::bad_alloc&) {
            VirtualProtect(address, rounded, old_protection, &old_protection);
            return map_failure(12);
        }
        if (existing->second.truncate_file != INVALID_HANDLE_VALUE &&
            !DuplicateHandle(GetCurrentProcess(), existing->second.truncate_file,
                             GetCurrentProcess(), &tail_entry->second.truncate_file, 0, FALSE,
                             DUPLICATE_SAME_ACCESS)) {
            const DWORD error = GetLastError();
            mappings.erase(tail_entry);
            VirtualProtect(address, rounded, old_protection, &old_protection);
            return map_failure(memory_error(error));
        }
        existing->second.length = requested - existing->second.region.start;
        existing->second.region.end = requested;
        return address;
    }

    // ART's managed heap (and JIT code cache) must live below 4GB: x86_64
    // compressed references are 32-bit negated absolute addresses, so a heap
    // allocated high makes JIT'd ref loads produce small-int garbage
    // pointers. Honor MAP_32BIT and below-4GB hints by allocating from the
    // low address range (hint first, then scan down from 4GB).
    const bool want_low_4gb = !fixed &&
        ((flags & map_32bit) != 0 ||
         (address != nullptr && requested + rounded > requested &&
          requested + rounded <= static_cast<size_t>(4ULL * 1024 * 1024 * 1024)));
    auto allocate_low_4gb = [&]() -> void* {
        constexpr uintptr_t kLowLimit = static_cast<uintptr_t>(4ULL * 1024 * 1024 * 1024);
        const DWORD protect = page_protection(protection, false);
        const uintptr_t granularity = sys.dwAllocationGranularity;
        const auto try_at = [&](uintptr_t candidate) -> void* {
            if (!section) {
                return VirtualAlloc(reinterpret_cast<void*>(candidate), rounded,
                                    MEM_RESERVE | MEM_COMMIT, protect);
            }
            if (candidate % granularity != 0) return nullptr;
            return MapViewOfFileEx(object.value, view_access,
                                   static_cast<DWORD>(view_offset >> 32),
                                   static_cast<DWORD>(view_offset), view_length,
                                   reinterpret_cast<void*>(candidate));
        };
        if (address != nullptr && requested >= sys.dwPageSize &&
            requested + rounded <= kLowLimit) {
            if (void* base = try_at(requested - prefix)) return base;
        }
        if (rounded >= kLowLimit) return nullptr;
        for (uintptr_t candidate = (kLowLimit - rounded) & ~(granularity - 1);
             candidate >= granularity; candidate -= granularity) {
            if (void* base = try_at(candidate)) return base;
            if (candidate == 0) break;
        }
        return nullptr;
    };
    auto allocate = [&](void* hint) -> void* {
        if (!section) {
            return VirtualAlloc(hint, rounded, MEM_RESERVE | MEM_COMMIT,
                                page_protection(protection, false));
        }
        return MapViewOfFileEx(object.value, view_access, static_cast<DWORD>(view_offset >> 32),
                               static_cast<DWORD>(view_offset), view_length, hint);
    };
    void* base = want_low_4gb ? allocate_low_4gb()
               : aligned_hint ? allocate(reinterpret_cast<void*>(requested - prefix)) : nullptr;
    if (!base && fixed) {
        const DWORD error = GetLastError();
        char trace[2]{};
        if (GetEnvironmentVariableA("WINAND_AOT_TRACE_EXCEPTIONS", trace,
                                    static_cast<DWORD>(sizeof(trace))) == 1 && trace[0] == '1') {
            MEMORY_BASIC_INFORMATION memory{};
            char message[256]{};
            const auto queried = VirtualQuery(reinterpret_cast<void*>(requested), &memory,
                                              sizeof(memory));
            const int count = std::snprintf(message, sizeof(message),
                "fixed mmap failed: addr=%p len=%llu error=%lu query=%llu base=%p size=%llu state=0x%lx type=0x%lx\r\n",
                reinterpret_cast<void*>(requested), static_cast<unsigned long long>(rounded), error,
                static_cast<unsigned long long>(queried), memory.AllocationBase,
                static_cast<unsigned long long>(memory.RegionSize), memory.State, memory.Type);
            DWORD written = 0;
            const HANDLE output = GetStdHandle(STD_ERROR_HANDLE);
            if (count > 0 && output && output != INVALID_HANDLE_VALUE)
                WriteFile(output, message, static_cast<DWORD>(count), &written, nullptr);
        }
        return map_failure(no_replace && error == ERROR_INVALID_ADDRESS ? 17 : memory_error(error));
    }
    if (!base && (flags & map_32bit) != 0) return map_failure(12);
    if (!base) base = allocate(nullptr);
    if (!base) return map_failure(memory_error(GetLastError()));
    void* result = static_cast<unsigned char*>(base) + prefix;
    region.start = reinterpret_cast<uintptr_t>(result);
    region.end = region.start + rounded;
    const HANDLE truncate_file = !anonymous && !ashmem ? file.value : INVALID_HANDLE_VALUE;
    Mapping mapping{base, rounded, section, copy, readable, writable, executable,
                    !anonymous && !ashmem && shared, 0, false, 0, 0, {},
                    std::move(region), truncate_file, {}};
    assign_guest_memory_identity(mapping);
    if (section) {
        try {
            mapping.shared_view = std::make_shared<SectionView>(base);
        } catch (const std::bad_alloc&) {
            UnmapViewOfFile(base);
            close_mapping_file(mapping);
            return map_failure(12);
        }
    }
    if (truncate_file != INVALID_HANDLE_VALUE) file.value = INVALID_HANDLE_VALUE;
    if (section) {
        DWORD old;
        if ((prefix && !VirtualProtect(base, prefix, PAGE_NOACCESS, &old)) ||
            !VirtualProtect(result, rounded, page_protection(protection, copy), &old)) {
            const DWORD error = GetLastError();
            release(mapping);
            close_mapping_file(mapping);
            return map_failure(memory_error(error));
        }
    }
    initialize_exec_generation(mapping);
    if ((protection & PROT_WRITE) && object_is_published(mapping.jit_backing_object)) {
        release(mapping);
        close_mapping_file(mapping);
        return map_failure(13);
    }
    try {
        mappings.emplace(reinterpret_cast<uintptr_t>(result), std::move(mapping));
    } catch (const std::bad_alloc&) {
        release(mapping);
        close_mapping_file(mapping);
        return map_failure(12);
    }
    return result;
}

void* mmap(void* address, size_t length, int protection, int flags, int fd, int64_t offset) {
    return mmap64(address, length, protection, flags, fd, offset);
}

void* mremap(void* address, size_t old_size, size_t new_size, int flags, ...) {
    const auto start = reinterpret_cast<uintptr_t>(address);
    size_t old_length, new_length;
    if (start % system_info().dwPageSize || !round_length(old_size, old_length) ||
        !round_length(new_size, new_length) || (flags & ~MREMAP_MAYMOVE)) return map_failure(22);

    std::lock_guard lock(mapping_mutex);
    const auto entry = mappings.find(start);
    if (entry == mappings.end() || entry->second.length != old_length) return map_failure(14);
    auto& mapping = entry->second;
    if (old_length == new_length) return address;
    if (!mapping.sealed_write_ranges.empty()) return map_failure(13);
    if (mapping.section) return map_failure(95);
    auto* bytes = static_cast<unsigned char*>(address);
    if (new_length < old_length) {
        if (!VirtualFree(bytes + new_length, old_length - new_length, MEM_DECOMMIT))
            return map_failure(memory_error(GetLastError()));
        mapping.length = new_length;
        mapping.region.end = start + new_length;
        bump_exec_generation(mapping);
        return address;
    }

    MEMORY_BASIC_INFORMATION original{};
    if (!VirtualQuery(address, &original, sizeof(original)) || original.RegionSize < old_length ||
        original.State != MEM_COMMIT) return map_failure(95);
    const auto protection = original.Protect;
    if (protection != PAGE_READWRITE && protection != PAGE_EXECUTE_READWRITE &&
        protection != PAGE_READONLY && protection != PAGE_EXECUTE_READ)
        return map_failure(95);
    MEMORY_BASIC_INFORMATION tail{};
    if (VirtualQuery(bytes + old_length, &tail, sizeof(tail)) &&
        tail.AllocationBase == address && tail.State == MEM_RESERVE &&
        tail.RegionSize >= new_length - old_length &&
        VirtualAlloc(bytes + old_length, new_length - old_length, MEM_COMMIT, protection)) {
        mapping.length = new_length;
        mapping.region.end = start + new_length;
        bump_exec_generation(mapping);
        return address;
    }
    if (!(flags & MREMAP_MAYMOVE)) return map_failure(12);

    void* replacement = VirtualAlloc(nullptr, new_length, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!replacement) return map_failure(memory_error(GetLastError()));
    std::memcpy(replacement, address, old_length);
    DWORD previous;
    if (!VirtualProtect(replacement, new_length, protection, &previous) ||
        ((protection == PAGE_EXECUTE_READ || protection == PAGE_EXECUTE_READWRITE) &&
         !FlushInstructionCache(GetCurrentProcess(), replacement, new_length)) ||
        !release(mapping)) {
        const auto error = GetLastError();
        VirtualFree(replacement, 0, MEM_RELEASE);
        return map_failure(memory_error(error));
    }
    auto node = mappings.extract(entry);
    node.key() = reinterpret_cast<uintptr_t>(replacement);
    node.mapped().base = replacement;
    node.mapped().length = new_length;
    node.mapped().region.start = node.key();
    node.mapped().region.end = node.key() + new_length;
    bump_exec_generation(node.mapped());
    mappings.insert(std::move(node));
    return replacement;
}

int munmap(void* address, size_t length) {
    size_t rounded;
    const auto start = reinterpret_cast<uintptr_t>(address);
    if (start % system_info().dwPageSize || !round_length(length, rounded)) return fail(22);
    std::unique_lock lock(mapping_mutex);
    auto entry = mappings.upper_bound(start);
    if (entry == mappings.begin()) return fail(22);
    --entry;
    auto& mapping = entry->second;
    const size_t offset = start - entry->first;
    if (offset >= mapping.length ||
        (offset == 0 ? rounded > mapping.length : rounded != mapping.length - offset))
        return fail(22);
    if (offset || rounded < mapping.length) {
        const uintptr_t unmap_end = start + rounded;
        for (const auto& sealed : mapping.sealed_write_ranges) {
            const auto sealed_start = reinterpret_cast<uintptr_t>(sealed.address);
            const auto sealed_end = sealed_start + sealed.length;
            if (start < sealed_end && sealed_start < unmap_end) return fail(13);
        }
    }
    if (!offset && rounded < mapping.length) {
        if (mapping.section) return fail(95);
        if (!VirtualFree(address, rounded, MEM_DECOMMIT))
            return fail(memory_error(GetLastError()));
        auto node = mappings.extract(entry);
        node.key() = start + rounded;
        node.mapped().length -= rounded;
        node.mapped().region.start += rounded;
        node.mapped().region.offset += rounded;
        node.mapped().jit_backing_offset += rounded;
        bump_exec_generation(node.mapped());
        mappings.insert(std::move(node));
        return 0;
    }
    if (offset) {
        if (mapping.section) return fail(95);
        if (!VirtualFree(address, rounded, MEM_DECOMMIT)) return fail(memory_error(GetLastError()));
        // The host reservation remains until the guest unmaps the surviving prefix.
        mapping.length = offset;
        mapping.region.end = start;
        bump_exec_generation(mapping);
        return 0;
    }
    if (!release(mapping)) return fail(memory_error(GetLastError()));
    Mapping released = std::move(mapping);
    mappings.erase(entry);
    discard_unmapped_code_object_ranges(released.jit_backing_object);
    released.shared_view.reset();
    apply_deferred_file_truncate(released);
    close_mapping_file(released);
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
    if (!mapping) return protect_current_stack_reserve(address, rounded, protection) ? 0 : fail(12);
    const auto end = start + rounded;
    const bool was_executable = currently_executable(start, rounded);
    const bool will_be_executable = (protection & PROT_EXEC) != 0;
    bool generation_invalidated = false;
    if ((protection & PROT_WRITE) && mapping->writable && mapping->executable &&
        !(protection & PROT_EXEC) &&
        was_executable &&
        object_is_published(mapping->jit_backing_object)) {
        // A permission transition that removes execute and grants write is an
        // explicit code-cache reuse boundary for this executable view. Withdraw
        // every executable alias before restoring writes; a separate writable
        // alias that remains non-executable still requires explicit invalidation.
        if (mapping->jit_backing_object) {
            bump_object_exec_generation(mapping->jit_backing_object, false);
            if (!restore_object_writable_aliases(mapping->jit_backing_object))
                return fail(13);
        } else {
            auto* mutable_mapping = const_cast<Mapping*>(mapping);
            bump_exec_generation(*mutable_mapping);
            mutable_mapping->jit_published = false;
        }
        generation_invalidated = true;
    }
    if (protection & PROT_WRITE) {
        for (const auto& sealed : mapping->sealed_write_ranges) {
            const auto sealed_start = reinterpret_cast<uintptr_t>(sealed.address);
            const auto sealed_end = sealed_start + sealed.length;
            if (start < sealed_end && sealed_start < end) return fail(13);
        }
    }
    if ((protection & PROT_WRITE) &&
        object_is_published(mapping->jit_backing_object)) return fail(13);
    if (((protection & PROT_READ) && !mapping->readable) ||
        ((protection & PROT_WRITE) && !mapping->writable) ||
        ((protection & PROT_EXEC) && !mapping->executable)) return fail(13);
    const auto translator = guest_jit_translator.load(std::memory_order_acquire);
    if (will_be_executable && !was_executable && translator) {
        if (protection & PROT_WRITE) return fail(13);
        auto* mutable_mapping = const_cast<Mapping*>(mapping);
        if (!publish_guest_code_locked(*mutable_mapping, start, rounded, false, true,
                                       page_protection(protection, mapping->copy)))
            return -1;
        return 0;
    }
    if (will_be_executable && !was_executable &&
        !FlushInstructionCache(GetCurrentProcess(), address, rounded))
        return fail(memory_error(GetLastError()));
    DWORD old;
    if (!VirtualProtect(address, rounded, page_protection(protection, mapping->copy), &old)) {
        return fail(memory_error(GetLastError()));
    }
    // Gaining or losing PROT_EXEC publishes/unpublishes code: new generation.
    if (mapping->executable && was_executable != will_be_executable &&
        !generation_invalidated) {
        auto* mutable_mapping = const_cast<Mapping*>(mapping);
        bump_exec_generation(*mutable_mapping);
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
    // MS_INVALIDATE discards cached views of the range: content may differ.
    if ((flags & MS_INVALIDATE) && mapping->executable) {
        if (mapping->jit_backing_object) {
            bump_object_exec_generation(mapping->jit_backing_object, false);
            if (!restore_object_writable_aliases(mapping->jit_backing_object))
                return fail(13);
        } else {
            auto* mutable_mapping = const_cast<Mapping*>(mapping);
            bump_exec_generation(*mutable_mapping);
            mutable_mapping->jit_published = false;
        }
    }
    return 0;
}

int madvise(void* address, size_t length, int advice) {
    const auto start = reinterpret_cast<uintptr_t>(address);
    const bool known_advice =
        (advice >= MADV_NORMAL && advice <= MADV_DONTNEED) ||
        advice == MADV_DONTFORK || advice == MADV_DOFORK;
    if (start % system_info().dwPageSize || !known_advice)
        return fail(22);
    if (!length) return 0;
    size_t rounded;
    if (!round_length(length, rounded) ||
        rounded > (std::numeric_limits<uintptr_t>::max)() - start) return fail(12);

    std::lock_guard lock(mapping_mutex);
    const auto* mapping = containing(start, rounded);
    if (!mapping) return fail(12);
    // WinAnd does not expose fork(). These hints therefore have no effect on
    // the current process, but ART and other Android runtimes rely on them
    // succeeding when configuring private code-cache mappings.
    if (advice == MADV_DONTFORK || advice == MADV_DOFORK) return 0;
    if (advice == MADV_WILLNEED) {
        WIN32_MEMORY_RANGE_ENTRY range{address, rounded};
        return PrefetchVirtualMemory(GetCurrentProcess(), 1, &range, 0)
            ? 0 : fail(memory_error(GetLastError()));
    }
    if (advice != MADV_DONTNEED) return 0;
    if (mapping->section) return fail(95);

    // Eagerly restore zero-fill while preserving the guest mapping and protections.
    const auto end = start + rounded;
    for (auto cursor = start; cursor < end;) {
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(reinterpret_cast<void*>(cursor), &region, sizeof(region)) ||
            region.State != MEM_COMMIT) return fail(12);
        if (region.Protect != PAGE_READWRITE && region.Protect != PAGE_EXECUTE_READWRITE)
            return fail(95);
        cursor = reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize;
    }
    if (mapping->executable) {
        if (mapping->jit_backing_object) {
            bump_object_exec_generation(mapping->jit_backing_object, false);
            if (!restore_object_writable_aliases(mapping->jit_backing_object))
                return fail(13);
        } else {
            auto* mutable_mapping = const_cast<Mapping*>(mapping);
            bump_exec_generation(*mutable_mapping);
            mutable_mapping->jit_published = false;
        }
    }
    std::memset(address, 0, rounded);
    if (mapping->executable) FlushInstructionCache(GetCurrentProcess(), address, rounded);
    return 0;
}

int posix_madvise(void* address, size_t length, int advice) {
    if (advice == POSIX_MADV_DONTNEED) return 0;
    const int saved = errno;
    const int error = madvise(address, length, advice) == 0 ? 0 : errno;
    errno = saved;
    return error;
}

namespace {

int set_residency_lock(const void* address, size_t length, bool lock_pages) {
    if (!length) return 0;
    const auto start = reinterpret_cast<uintptr_t>(address);
    if (length > (std::numeric_limits<uintptr_t>::max)() - start) return fail(22);

    const auto page = system_info().dwPageSize;
    const auto base = start & ~static_cast<uintptr_t>(page - 1);
    size_t rounded;
    if (!round_length(length + (start - base), rounded)) return fail(22);
    if (rounded > (std::numeric_limits<uintptr_t>::max)() - base) return fail(22);

    std::lock_guard lock(mapping_mutex);
    if (!containing(base, rounded)) return fail(12);
    auto* region = reinterpret_cast<void*>(base);
    if (lock_pages ? VirtualLock(region, rounded) : VirtualUnlock(region, rounded)) return 0;
    const DWORD error = GetLastError();
    if (!lock_pages && error == ERROR_NOT_LOCKED) return 0;
    if (error == ERROR_WORKING_SET_QUOTA) return fail(12);
    return fail(memory_error(error));
}

} // namespace

namespace bionic::vfs {

bool defer_mapped_file_truncate(HANDLE file, int64_t length) {
    if (!file || file == INVALID_HANDLE_VALUE || length < 0) return false;
    BY_HANDLE_FILE_INFORMATION identity{};
    LARGE_INTEGER size{};
    if (!GetFileInformationByHandle(file, &identity) || !GetFileSizeEx(file, &size) ||
        length > size.QuadPart)
        return false;
    const auto key = std::pair{static_cast<uint64_t>(identity.dwVolumeSerialNumber),
        (static_cast<uint64_t>(identity.nFileIndexHigh) << 32) | identity.nFileIndexLow};
    if (!key.first || !key.second) return false;
    std::lock_guard lock(::mapping_mutex);
    bool mapped = false;
    for (const auto& [address, mapping] : ::mappings) {
        static_cast<void>(address);
        if (mapping.region.device == key.first && mapping.region.inode == key.second) {
            mapped = true;
            break;
        }
    }
    if (!mapped) return false;
    ::deferred_file_truncates.insert_or_assign(key, length);
    return true;
}

} // namespace bionic::vfs

int mlock(const void* address, size_t length) {
    return set_residency_lock(address, length, true);
}

int munlock(const void* address, size_t length) {
    return set_residency_lock(address, length, false);
}

int mincore(void* address, size_t length, unsigned char* residency) {
    const auto start = reinterpret_cast<uintptr_t>(address);
    const auto page = system_info().dwPageSize;
    if (start % page) return fail(22);
    if (!length) return 0;
    size_t rounded;
    if (!round_length(length, rounded) ||
        rounded > (std::numeric_limits<uintptr_t>::max)() - start) return fail(12);
    if (!residency) return fail(14);

    std::lock_guard lock(mapping_mutex);
    for (auto cursor = start; cursor < start + rounded;) {
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(reinterpret_cast<void*>(cursor), &region, sizeof(region)) ||
            region.State != MEM_COMMIT) return fail(12);
        const auto base = reinterpret_cast<uintptr_t>(region.BaseAddress);
        const auto available = region.RegionSize - (cursor - base);
        cursor += std::min(available, start + rounded - cursor);
    }

    PSAPI_WORKING_SET_EX_INFORMATION pages[128]{};
    const size_t count = rounded / page;
    for (size_t offset = 0; offset < count;) {
        const size_t batch = std::min(count - offset, std::size(pages));
        for (size_t index = 0; index < batch; ++index)
            pages[index].VirtualAddress = reinterpret_cast<void*>(start + (offset + index) * page);
        if (!K32QueryWorkingSetEx(GetCurrentProcess(), pages, static_cast<DWORD>(batch * sizeof(pages[0]))))
            return fail(memory_error(GetLastError()));
        for (size_t index = 0; index < batch; ++index)
            residency[offset + index] = pages[index].VirtualAttributes.Valid ? 1 : 0;
        offset += batch;
    }
    return 0;
}

// WUGE executable-memory generations (see docs/design/6-Unified-Guest-Execution.md).
// These are WinAnd-internal query APIs, not guest syscalls: translators use
// them to validate that a cached translation still matches the current
// source generation before entering it.
extern "C" BIONIC_API uint64_t winand_guest_exec_generation(const void* address) {
    if (!address) return 0;
    std::lock_guard lock(mapping_mutex);
    return exec_generation_locked(reinterpret_cast<uintptr_t>(address));
}

extern "C" BIONIC_API uint64_t winand_guest_exec_range_generation(const void* address,
                                                                     size_t length) {
    if (!address || !length) return 0;
    const auto start = reinterpret_cast<uintptr_t>(address);
    if (length > (std::numeric_limits<uintptr_t>::max)() - start) return 0;
    std::lock_guard lock(mapping_mutex);
    const uint64_t first = exec_generation_locked(start);
    if (!first) return 0;
    const uint64_t last = exec_generation_locked(start + length - 1);
    return last == first ? first : 0;
}
// WUGE: JIT code publication and alias tracking.

namespace {

Mapping* mapping_for_code_range_locked(uintptr_t start, size_t length) {
    if (!length || length > (std::numeric_limits<uintptr_t>::max)() - start)
        return nullptr;
    return const_cast<Mapping*>(containing(start, length));
}

bool currently_executable(uintptr_t start, size_t length) {
    const uintptr_t end = start + length;
    for (uintptr_t cursor = start; cursor < end;) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<void*>(cursor), &info, sizeof(info)) ||
            info.State != MEM_COMMIT)
            return false;
        const DWORD protection = info.Protect & 0xff;
        if (protection != PAGE_EXECUTE && protection != PAGE_EXECUTE_READ &&
            protection != PAGE_EXECUTE_READWRITE && protection != PAGE_EXECUTE_WRITECOPY)
            return false;
        const uintptr_t region_end = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
        if (region_end <= cursor) return false;
        cursor = std::min(region_end, end);
    }
    return true;
}

bool currently_readable(uintptr_t start, size_t length) {
    const uintptr_t end = start + length;
    for (uintptr_t cursor = start; cursor < end;) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<void*>(cursor), &info, sizeof(info)) ||
            info.State != MEM_COMMIT)
            return false;
        switch (info.Protect & 0xff) {
            case PAGE_READONLY:
            case PAGE_READWRITE:
            case PAGE_WRITECOPY:
            case PAGE_EXECUTE_READ:
            case PAGE_EXECUTE_READWRITE:
            case PAGE_EXECUTE_WRITECOPY:
                break;
            default:
                return false;
        }
        const uintptr_t region_end = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
        if (region_end <= cursor) return false;
        cursor = std::min(region_end, end);
    }
    return true;
}

bool currently_writable(uintptr_t start, size_t length) {
    const uintptr_t end = start + length;
    for (uintptr_t cursor = start; cursor < end;) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<void*>(cursor), &info, sizeof(info)) ||
            info.State != MEM_COMMIT || !protection_is_writable(info.Protect))
            return false;
        const uintptr_t region_end = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
        if (region_end <= cursor) return false;
        cursor = std::min(region_end, end);
    }
    return true;
}

void* writable_code_alias_locked(const Mapping& source, uintptr_t code, size_t length) {
    const auto code_relative = code - source.region.start;
    if (source.jit_backing_offset > (std::numeric_limits<uint64_t>::max)() - code_relative)
        return nullptr;
    const auto backing_start = source.jit_backing_offset + code_relative;
    if (!source.jit_backing_object)
        return currently_writable(code, length) ? reinterpret_cast<void*>(code) : nullptr;
    for (const auto& [base, candidate] : mappings) {
        (void)base;
        if (candidate.jit_backing_object != source.jit_backing_object ||
            backing_start < candidate.jit_backing_offset)
            continue;
        const auto relative = backing_start - candidate.jit_backing_offset;
        if (relative > candidate.length || length > candidate.length - relative)
            continue;
        const auto alias = candidate.region.start + static_cast<uintptr_t>(relative);
        if (currently_writable(alias, length)) return reinterpret_cast<void*>(alias);
    }
    return nullptr;
}

bool translate_guest_code_locked(uintptr_t start, size_t length, void* writable_alias) {
    const auto translator = guest_jit_translator.load(std::memory_order_acquire);
    if (!translator) return fail(95), false;
    if (!writable_alias) return fail(13), false;
    if (translator(reinterpret_cast<void*>(start), writable_alias, length) != 0)
        return fail(95), false;
    return true;
}

uint64_t publish_guest_code_locked(Mapping& mapping, uintptr_t start, size_t length,
                                   bool require_executable, bool apply_final_protection,
                                   DWORD final_protection) {
    if (!mapping.executable || !length ||
        (require_executable && !currently_executable(start, length)))
        return fail(13), 0;

    constexpr size_t max_publication_size = 16 * 1024 * 1024;
    if (length > max_publication_size) return fail(7), 0;
    const uint64_t displacement = static_cast<uint64_t>(start - mapping.region.start);
    if (mapping.jit_backing_offset >
            (std::numeric_limits<uint64_t>::max)() - displacement ||
        length > (std::numeric_limits<uint64_t>::max)() -
            (mapping.jit_backing_offset + displacement))
        return fail(75), 0;
    const uint64_t backing_start = mapping.jit_backing_offset + displacement;

    if (!currently_readable(start, length)) return fail(13), 0;

    if (mapping.jit_backing_object)
        bump_object_exec_generation(mapping.jit_backing_object, false);
    else {
        mapping.jit_published = false;
        bump_exec_generation(mapping);
    }

    if (mapping.jit_backing_object) {
        try {
            auto& ranges = published_code_ranges[mapping.jit_backing_object];
            ranges.reserve(ranges.size() + 1);
        } catch (const std::bad_alloc&) {
            return fail(12), 0;
        }
    }

    void* writable_alias = writable_code_alias_locked(mapping, start, length);
    if (!writable_alias) return fail(13), 0;

    std::vector<unsigned char> original;
    try {
        original.resize(length);
    } catch (const std::bad_alloc&) {
        return fail(12), 0;
    }
    std::memcpy(original.data(), reinterpret_cast<const void*>(start), length);
    if (std::memcmp(writable_alias, original.data(), length) != 0)
        return fail(13), 0;

    const auto rollback = [&](int error) -> uint64_t {
        if (mapping.jit_backing_object &&
            !restore_object_writable_aliases(mapping.jit_backing_object))
            return fail(13), 0;
        if (!currently_writable(reinterpret_cast<uintptr_t>(writable_alias), length))
            return fail(13), 0;
        std::memcpy(writable_alias, original.data(), length);
        if (!FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(start), length))
            return fail(memory_error(GetLastError())), 0;
        return fail(error), 0;
    };

    if (!translate_guest_code_locked(start, length, writable_alias)) {
        const int translation_error = errno ? errno : 95;
        return rollback(translation_error);
    }
    if (mapping.jit_backing_object &&
        !seal_object_writable_aliases(mapping.jit_backing_object))
        return rollback(13);
    if (!FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(start), length))
        return rollback(memory_error(GetLastError()));

    if (apply_final_protection) {
        DWORD ignored = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(start), length, final_protection, &ignored))
            return rollback(memory_error(GetLastError()));
    }

    if (mapping.jit_backing_object) {
        const auto generation = bump_object_exec_generation(mapping.jit_backing_object, true);
        published_code_ranges[mapping.jit_backing_object].push_back(
            {backing_start, backing_start + length, generation});
        return generation;
    }
    mapping.jit_published = true;
    return mapping.exec_generation;
}

} // namespace

extern "C" BIONIC_API void winand_guest_jit_set_translator(GuestJitTranslator translator) {
    guest_jit_translator.store(translator, std::memory_order_release);
}

extern "C" BIONIC_API uint64_t winand_guest_jit_publish(void* code, size_t length) {
    constexpr size_t max_publication_size = 16 * 1024 * 1024;
    if (!length || length > max_publication_size) return fail(7), 0;
    std::lock_guard lock(mapping_mutex);
    const auto start = reinterpret_cast<uintptr_t>(code);
    auto* mapping = code ? mapping_for_code_range_locked(start, length) : nullptr;
    if (!mapping) return fail(22), 0;
    return publish_guest_code_locked(*mapping, start, length, true, false, 0);
}

extern "C" BIONIC_API uint64_t winand_guest_jit_invalidate(void* code, size_t length) {
    std::lock_guard lock(mapping_mutex);
    const auto start = reinterpret_cast<uintptr_t>(code);
    auto* source = code ? mapping_for_code_range_locked(start, length) : nullptr;
    if (!source) return 0;
    if (!source->jit_backing_object) {
        if (!source->executable) return 0;
        bump_exec_generation(*source);
        source->jit_published = false;
        return source->exec_generation;
    }

    const uint64_t generation = bump_object_exec_generation(source->jit_backing_object, false);
    if (!restore_object_writable_aliases(source->jit_backing_object)) {
        fail(13);
        return 0;
    }
    return generation;
}

extern "C" BIONIC_API uint64_t winand_guest_jit_generation(const void* code, size_t length) {
    std::lock_guard lock(mapping_mutex);
    const auto start = reinterpret_cast<uintptr_t>(code);
    const auto* mapping = code ? mapping_for_code_range_locked(start, length) : nullptr;
    return mapping && mapping->executable ? mapping->exec_generation : 0;
}

extern "C" BIONIC_API int winand_guest_jit_query(const void* code, size_t length,
                                                     winand_guest_code_identity* identity) {
    if (identity) *identity = {};
    if (!code || !length || !identity) return fail(22);

    const auto start = reinterpret_cast<uintptr_t>(code);
    std::lock_guard lock(mapping_mutex);
    const auto* mapping = mapping_for_code_range_locked(start, length);
    if (!mapping || !mapping->executable || !mapping->exec_generation ||
        !mapping->jit_published ||
        !currently_executable(start, length) || !mapping->jit_backing_object)
        return fail(22);

    const auto displacement = static_cast<uint64_t>(start - mapping->region.start);
    if (mapping->jit_backing_offset >
        (std::numeric_limits<uint64_t>::max)() - displacement)
        return fail(75);
    const uint64_t backing_offset = mapping->jit_backing_offset + displacement;
    if (!object_range_is_published(mapping->jit_backing_object, backing_offset,
                                   length, mapping->exec_generation))
        return fail(22);
    identity->object_id = mapping->jit_backing_object;
    identity->backing_offset = backing_offset;
    identity->object_generation = mapping->exec_generation;
    return 0;
}

extern "C" BIONIC_API uint64_t winand_guest_jit_track_alias(void* code, size_t length,
    const void* source, size_t source_offset) {
    std::lock_guard lock(mapping_mutex);
    const auto start = reinterpret_cast<uintptr_t>(code);
    const auto source_start = reinterpret_cast<uintptr_t>(source);
    auto* alias_mapping = code ? mapping_for_code_range_locked(start, length) : nullptr;
    const auto* source_mapping = source
        ? mapping_for_code_range_locked(source_start, length) : nullptr;
    if (!alias_mapping || !source_mapping || !alias_mapping->executable ||
        alias_mapping->jit_backing_object != source_mapping->jit_backing_object ||
        source_offset > source_mapping->length - (source_start - source_mapping->region.start) ||
        length > source_mapping->length - (source_start - source_mapping->region.start) - source_offset)
        return 0;
    const uint64_t source_relative = static_cast<uint64_t>(source_start - source_mapping->region.start);
    const uint64_t alias_relative = static_cast<uint64_t>(start - alias_mapping->region.start);
    if (source_mapping->jit_backing_offset >
            (std::numeric_limits<uint64_t>::max)() - source_relative ||
        alias_mapping->jit_backing_offset >
            (std::numeric_limits<uint64_t>::max)() - alias_relative)
        return 0;
    const uint64_t source_base = source_mapping->jit_backing_offset + source_relative;
    if (source_base > (std::numeric_limits<uint64_t>::max)() - source_offset ||
        alias_mapping->jit_backing_offset + alias_relative != source_base + source_offset)
        return 0;
    return alias_mapping->exec_generation;
}
