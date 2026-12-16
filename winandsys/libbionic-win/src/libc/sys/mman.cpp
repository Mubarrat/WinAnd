#include <Windows.h>
#include <Psapi.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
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
#include "libc/tls.h"
#include "winand/mapped_image.h"
#include "winand/guest_syscall.h"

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
    uint64_t translated_begin;
    uint64_t translated_end;
};

class CodeExecutionGate {
public:
    bool acquire() noexcept {
        auto observed = state_.load(std::memory_order_acquire);
        for (;;) {
            if (observed & closed_bit) return false;
            if ((observed & count_mask) == count_mask) return false;
            if (state_.compare_exchange_weak(observed, observed + 1,
                    std::memory_order_acquire, std::memory_order_relaxed))
                return true;
        }
    }

    void release() noexcept {
        const auto previous = state_.fetch_sub(1, std::memory_order_release);
        if ((previous & count_mask) == 1 && (previous & closed_bit)) {
            state_.notify_all();
        }
    }

    bool close_and_wait() noexcept {
        const auto previous = state_.fetch_or(closed_bit, std::memory_order_acq_rel);
        const bool owner = !(previous & closed_bit);
        auto observed = state_.load(std::memory_order_acquire);
        while (observed & count_mask) {
            state_.wait(observed, std::memory_order_acquire);
            observed = state_.load(std::memory_order_acquire);
        }
        return owner;
    }

    void reopen() noexcept {
        state_.store(0, std::memory_order_release);
        state_.notify_all();
    }

private:
    static constexpr uint64_t closed_bit = uint64_t{1} << 63;
    static constexpr uint64_t count_mask = ~closed_bit;
    std::atomic<uint64_t> state_{0};
};

struct ActiveCodeExecution {
    explicit ActiveCodeExecution(std::shared_ptr<CodeExecutionGate> value)
        : gate(std::move(value)) {}
    ~ActiveCodeExecution() { if (active) gate->release(); }

    std::shared_ptr<CodeExecutionGate> gate;
    bool active = false;
};

class CodeExecutionGatePause {
public:
    explicit CodeExecutionGatePause(std::shared_ptr<CodeExecutionGate> gate)
        : gate_(std::move(gate)), owner_(gate_->close_and_wait()) {}
    ~CodeExecutionGatePause() { if (owner_) gate_->reopen(); }

    CodeExecutionGatePause(const CodeExecutionGatePause&) = delete;
    CodeExecutionGatePause& operator=(const CodeExecutionGatePause&) = delete;

private:
    std::shared_ptr<CodeExecutionGate> gate_;
    bool owner_;
};

struct SectionView {
    explicit SectionView(void* value) : base(value) {}
    ~SectionView() { if (base) UnmapViewOfFile(base); }
    void* base;
};

std::mutex mapping_mutex;
std::map<uintptr_t, Mapping> mappings;
std::map<uint64_t, std::vector<PublishedCodeRange>> published_code_ranges;
std::map<uint64_t, std::shared_ptr<CodeExecutionGate>> code_execution_gates;
std::map<const void*, std::vector<bionic::vfs::MappingRegion>> loaded_images;
std::map<std::pair<uint64_t, uint64_t>, int64_t> deferred_file_truncates;
using GuestJitTranslator = int (*)(void*, void*, size_t);
std::atomic<GuestJitTranslator> guest_jit_translator{nullptr};

std::shared_ptr<CodeExecutionGate> execution_gate_locked(uint64_t object_id) {
    const auto found = code_execution_gates.find(object_id);
    if (found != code_execution_gates.end()) return found->second;
    try {
        auto gate = std::make_shared<CodeExecutionGate>();
        return code_execution_gates.try_emplace(object_id, std::move(gate)).first->second;
    } catch (const std::bad_alloc&) {
        return {};
    }
}

struct DynamicSyscallTrap {
    uint64_t object_id;
    uint64_t generation;
};
std::mutex dynamic_syscall_traps_mutex;
std::map<uintptr_t, DynamicSyscallTrap> dynamic_syscall_traps;
std::mutex dynamic_syscall_handler_mutex;
PVOID dynamic_syscall_handler_registration = nullptr;

struct DynamicTranslationContext {
    uintptr_t start;
    size_t instruction_length;
    uint64_t object_id;
    uint64_t backing_start;
    std::vector<uintptr_t> syscall_sites;
};
thread_local DynamicTranslationContext* active_translation_context = nullptr;

bool object_range_is_published(uint64_t object_id, uint64_t begin, uint64_t length,
                               uint64_t generation);
bool mapping_backing_range(const Mapping& mapping, uintptr_t start, size_t length,
                           uint64_t& backing_start);

bool dynamic_syscall_trap_is_current(uintptr_t site) {
    if (site > (std::numeric_limits<uintptr_t>::max)() - 2) return false;
    const std::lock_guard mapping_lock(mapping_mutex);
    // Publication and invalidation always take mapping_mutex before this lock.
    // Read the trap and its mapping generation under the same lock pair so a
    // generation retag cannot make a valid trap look stale between snapshots.
    const std::lock_guard trap_lock(dynamic_syscall_traps_mutex);
    const auto trap_it = dynamic_syscall_traps.find(site);
    if (trap_it == dynamic_syscall_traps.end()) return false;
    const auto& trap = trap_it->second;
    auto mapping_it = mappings.upper_bound(site);
    if (mapping_it == mappings.begin()) return false;
    --mapping_it;
    const auto& mapping = mapping_it->second;
    if (!mapping.executable || !mapping.jit_published || site < mapping.region.start ||
        site - mapping.region.start > mapping.length ||
        2 > mapping.length - (site - mapping.region.start) ||
        mapping.jit_backing_object != trap.object_id)
        return false;

    const uint64_t displacement = static_cast<uint64_t>(site - mapping.region.start);
    if (mapping.jit_backing_offset >
        (std::numeric_limits<uint64_t>::max)() - displacement)
        return false;
    const uint64_t backing_site = mapping.jit_backing_offset + displacement;
    if (backing_site > (std::numeric_limits<uint64_t>::max)() - 2) return false;
    return object_range_is_published(trap.object_id, backing_site, 2, trap.generation);
}

LONG CALLBACK HandleDynamicGuestSyscall(EXCEPTION_POINTERS* exception) {
    if (!exception || !exception->ExceptionRecord || !exception->ContextRecord ||
        exception->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    auto& cpu = *exception->ContextRecord;
    if (!dynamic_syscall_trap_is_current(static_cast<uintptr_t>(cpu.Rip)))
        return EXCEPTION_CONTINUE_SEARCH;
    const auto result = winand_guest_raw_syscall(
        static_cast<int64_t>(cpu.Rax), cpu.Rdi, cpu.Rsi, cpu.Rdx,
        cpu.R10, cpu.R8, cpu.R9);
    winand_reinstall_guest_fs();
    cpu.Rax = static_cast<uint64_t>(result);
    cpu.Rip += 2;
    cpu.Rcx = cpu.Rip;
    cpu.R11 = cpu.EFlags;
    return EXCEPTION_CONTINUE_EXECUTION;
}

bool ensure_dynamic_syscall_handler() {
    const std::lock_guard lock(dynamic_syscall_handler_mutex);
    if (!dynamic_syscall_handler_registration)
        dynamic_syscall_handler_registration =
            AddVectoredExceptionHandler(1, HandleDynamicGuestSyscall);
    return dynamic_syscall_handler_registration != nullptr;
}

void retire_dynamic_syscall_traps(uintptr_t start, size_t length) {
    if (!length || start > (std::numeric_limits<uintptr_t>::max)() - length) return;
    const uintptr_t end = start + length;
    const std::lock_guard lock(dynamic_syscall_traps_mutex);
    // A translated SYSCALL occupies two bytes. Invalidation can begin at its
    // second byte, so remove entries whose instruction overlaps the range,
    // rather than only entries whose starting address lies inside it.
    const uintptr_t first_overlapping_site = start ? start - 1 : start;
    dynamic_syscall_traps.erase(dynamic_syscall_traps.lower_bound(first_overlapping_site),
                                dynamic_syscall_traps.lower_bound(end));
}

void retire_dynamic_syscall_traps(uint64_t object_id, uint64_t backing_start,
                                 uint64_t length) {
    if (!object_id || !length ||
        length > (std::numeric_limits<uint64_t>::max)() - backing_start)
        return;
    const uint64_t backing_end = backing_start + length;
    const std::lock_guard lock(dynamic_syscall_traps_mutex);
    for (const auto& [base, mapping] : mappings) {
        (void)base;
        if (mapping.jit_backing_object != object_id ||
            mapping.jit_backing_offset >
                (std::numeric_limits<uint64_t>::max)() - mapping.length)
            continue;
        const uint64_t mapping_end = mapping.jit_backing_offset + mapping.length;
        const uint64_t overlap_start = (std::max)(backing_start, mapping.jit_backing_offset);
        const uint64_t overlap_end = (std::min)(backing_end, mapping_end);
        if (overlap_start >= overlap_end) continue;
        const uintptr_t guest_start = mapping.region.start +
            static_cast<uintptr_t>(overlap_start - mapping.jit_backing_offset);
        const uintptr_t guest_end = guest_start +
            static_cast<uintptr_t>(overlap_end - overlap_start);
        const uintptr_t first_overlapping_site = guest_start ? guest_start - 1 : guest_start;
        dynamic_syscall_traps.erase(dynamic_syscall_traps.lower_bound(first_overlapping_site),
                                    dynamic_syscall_traps.lower_bound(guest_end));
    }
}

void relocate_dynamic_syscall_traps(uintptr_t old_start, size_t length,
                                    uintptr_t new_start, uint64_t object_id) {
    if (!length || old_start > (std::numeric_limits<uintptr_t>::max)() - length ||
        new_start > (std::numeric_limits<uintptr_t>::max)() - length)
        return;
    const uintptr_t old_end = old_start + length;
    const std::lock_guard lock(dynamic_syscall_traps_mutex);
    auto trap = dynamic_syscall_traps.lower_bound(old_start);
    while (trap != dynamic_syscall_traps.end() && trap->first < old_end) {
        auto current = trap++;
        if (current->second.object_id != object_id) continue;
        auto node = dynamic_syscall_traps.extract(current);
        node.key() = new_start + (node.key() - old_start);
        if (!dynamic_syscall_traps.insert(std::move(node)).inserted) continue;
    }
}

void commit_dynamic_syscall_traps(const DynamicTranslationContext& context,
                                  uint64_t generation) {
    if (context.syscall_sites.empty()) return;
    const std::lock_guard lock(dynamic_syscall_traps_mutex);
    for (const auto site : context.syscall_sites) {
        const auto trap = dynamic_syscall_traps.find(site);
        if (trap != dynamic_syscall_traps.end()) trap->second.generation = generation;
    }
}

void retag_dynamic_syscall_traps(uint64_t object_id, uint64_t backing_start,
                                 size_t length, uint64_t generation) {
    if (!object_id || !length || length >
        (std::numeric_limits<uint64_t>::max)() - backing_start)
        return;
    const uint64_t backing_end = backing_start + length;
    const std::lock_guard trap_lock(dynamic_syscall_traps_mutex);
    for (auto& [site, trap] : dynamic_syscall_traps) {
        if (trap.object_id != object_id) continue;
        auto mapping_it = mappings.upper_bound(site);
        if (mapping_it == mappings.begin()) continue;
        --mapping_it;
        const auto& mapping = mapping_it->second;
        uint64_t site_backing = 0;
        if (mapping.jit_backing_object == object_id &&
            mapping_backing_range(mapping, site, 2, site_backing) &&
            backing_start <= site_backing && site_backing <= backing_end &&
            2 <= backing_end - site_backing)
            trap.generation = generation;
    }
}

bool currently_executable(uintptr_t start, size_t length);
int fail(int error);
uint64_t publish_guest_code_locked(Mapping& mapping, uintptr_t start, size_t length,
                                   size_t instruction_length, bool require_executable,
                                   bool apply_final_protection, DWORD final_protection,
                                   bool seal_writable_aliases = true,
                                   bool force_retranslation = false);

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
    mapping.jit_published = false;
    if (mapping.jit_backing_object)
        published_code_ranges.erase(mapping.jit_backing_object);
    const uint64_t generation =
        next_exec_generation.fetch_add(1, std::memory_order_relaxed);
    mapping.exec_generation = generation;
    if (!mapping.jit_backing_object) return;
    {
        const std::lock_guard trap_lock(dynamic_syscall_traps_mutex);
        for (auto trap = dynamic_syscall_traps.begin(); trap != dynamic_syscall_traps.end();) {
            if (trap->second.object_id == mapping.jit_backing_object)
                trap = dynamic_syscall_traps.erase(trap);
            else
                ++trap;
        }
    }
    for (auto& [base, alias] : mappings) {
        (void)base;
        if (alias.jit_backing_object == mapping.jit_backing_object) {
            alias.exec_generation = generation;
            alias.jit_published = false;
        }
    }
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

const SYSTEM_INFO& system_info();

bool seal_object_writable_aliases(uint64_t object_id, uint64_t backing_start,
                                  size_t backing_length) {
    if (!object_id || !backing_length ||
        backing_length > (std::numeric_limits<uint64_t>::max)() - backing_start)
        return false;
    const uint64_t backing_end = backing_start + backing_length;
    const uint64_t page_size = system_info().dwPageSize;
    try {
        for (auto& [base, mapping] : mappings) {
            (void)base;
            if (mapping.jit_backing_object != object_id) continue;
            if (mapping.jit_backing_offset >
                (std::numeric_limits<uint64_t>::max)() - mapping.length)
                goto rollback;
            const uint64_t mapping_backing_end = mapping.jit_backing_offset + mapping.length;
            const uint64_t overlap_begin = std::max(backing_start, mapping.jit_backing_offset);
            const uint64_t overlap_end = std::min(backing_end, mapping_backing_end);
            if (overlap_begin >= overlap_end) continue;
            const uint64_t relative_begin = overlap_begin - mapping.jit_backing_offset;
            const uint64_t relative_end = overlap_end - mapping.jit_backing_offset;
            const auto mapping_start = static_cast<uintptr_t>(mapping.region.start);
            if (relative_end > mapping.length || mapping_start >
                (std::numeric_limits<uintptr_t>::max)() - mapping.length)
                goto rollback;
            const auto raw_start = mapping_start + static_cast<uintptr_t>(relative_begin);
            const auto raw_end = mapping_start + static_cast<uintptr_t>(relative_end);
            // VirtualProtect applies to complete pages. Keep partial boundary
            // pages writable because unrelated allocator metadata may share
            // them with a published method (ART's first code page does).
            if (raw_start > (std::numeric_limits<uintptr_t>::max)() - (page_size - 1))
                goto rollback;
            const auto start = (raw_start + static_cast<uintptr_t>(page_size - 1)) &
                ~(static_cast<uintptr_t>(page_size) - 1);
            const auto end = raw_end & ~(static_cast<uintptr_t>(page_size) - 1);
            if (start >= end) continue;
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
    // Writable protection is shared at the backing-object level by the
    // current alias registry. Never reopen aliases while any translated code
    // in the object remains published, even if a caller missed its range
    // preflight. Page-scoped restoration can relax this whole-object guard.
    const auto published = published_code_ranges.find(object_id);
    if (published != published_code_ranges.end() && !published->second.empty())
        return false;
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
    const auto after = std::upper_bound(ranges->second.begin(), ranges->second.end(), begin,
        [](uint64_t address, const PublishedCodeRange& range) {
            return address < range.begin;
        });
    if (after == ranges->second.begin()) return false;
    const auto& range = *std::prev(after);
    return (!generation || range.generation == generation) &&
        begin >= range.begin && end <= range.end;
}

bool object_range_is_fully_published(uint64_t object_id, uint64_t begin, uint64_t length) {
    if (!object_id || !length || length > (std::numeric_limits<uint64_t>::max)() - begin)
        return false;
    const auto ranges = published_code_ranges.find(object_id);
    if (ranges == published_code_ranges.end()) return false;

    const uint64_t end = begin + length;
    auto range = std::upper_bound(ranges->second.begin(), ranges->second.end(), begin,
        [](uint64_t address, const PublishedCodeRange& candidate) {
            return address < candidate.begin;
        });
    if (range != ranges->second.begin()) --range;
    uint64_t covered_until = begin;
    for (; range != ranges->second.end() && covered_until < end; ++range) {
        if (range->end <= covered_until) continue;
        if (range->begin > covered_until) return false;
        covered_until = (std::min)(end, range->end);
    }
    return covered_until == end;
}

bool object_has_published_bytes_outside_range(uint64_t object_id, uint64_t begin,
                                              uint64_t length) {
    if (!object_id || !length || length >
        (std::numeric_limits<uint64_t>::max)() - begin)
        return true;
    const auto ranges = published_code_ranges.find(object_id);
    if (ranges == published_code_ranges.end()) return false;
    const uint64_t end = begin + length;
    return std::any_of(ranges->second.begin(), ranges->second.end(),
        [begin, end](const PublishedCodeRange& range) {
            return range.begin < begin || range.end > end;
        });
}

uint64_t object_range_generation(uint64_t object_id, uint64_t begin, uint64_t length) {
    if (!object_id || !length || length > (std::numeric_limits<uint64_t>::max)() - begin)
        return 0;
    const auto ranges = published_code_ranges.find(object_id);
    if (ranges == published_code_ranges.end()) return 0;
    const auto after = std::upper_bound(ranges->second.begin(), ranges->second.end(), begin,
        [](uint64_t address, const PublishedCodeRange& range) {
            return address < range.begin;
        });
    if (after == ranges->second.begin()) return 0;
    const auto& range = *std::prev(after);
    return begin + length <= range.end ? range.generation : 0;
}

uint64_t object_range_generation_with_translated_prefix(
    uint64_t object_id, uint64_t begin, uint64_t length, uint64_t instruction_length) {
    if (!instruction_length || instruction_length > length ||
        length > (std::numeric_limits<uint64_t>::max)() - begin)
        return 0;
    const auto ranges = published_code_ranges.find(object_id);
    if (ranges == published_code_ranges.end()) return 0;
    const auto after = std::upper_bound(ranges->second.begin(), ranges->second.end(), begin,
        [](uint64_t address, const PublishedCodeRange& range) {
            return address < range.begin;
        });
    if (after == ranges->second.begin()) return 0;
    const auto& range = *std::prev(after);
    const uint64_t end = begin + length;
    const uint64_t instruction_end = begin + instruction_length;
    return end <= range.end && begin >= range.translated_begin &&
        instruction_end <= range.translated_end ? range.generation : 0;
}

size_t object_translated_prefix_length(uint64_t object_id, uint64_t begin,
                                       size_t allocation_length) {
    if (!object_id || !allocation_length ||
        allocation_length > (std::numeric_limits<uint64_t>::max)() - begin)
        return 0;
    const auto ranges = published_code_ranges.find(object_id);
    if (ranges == published_code_ranges.end()) return 0;
    const auto after = std::upper_bound(ranges->second.begin(), ranges->second.end(), begin,
        [](uint64_t address, const PublishedCodeRange& range) {
            return address < range.begin;
        });
    if (after == ranges->second.begin()) return 0;
    const auto& range = *std::prev(after);
    if (range.begin > begin || begin + allocation_length > range.end ||
        range.translated_begin != begin || range.translated_end < begin)
        return 0;
    return static_cast<size_t>((std::min)(range.translated_end,
        begin + allocation_length) - begin);
}

bool published_ranges_overlap(const std::vector<PublishedCodeRange>& ranges,
                              uint64_t begin, uint64_t end) {
    if (begin >= end) return false;
    const auto range = std::lower_bound(ranges.begin(), ranges.end(), begin,
        [](const PublishedCodeRange& candidate, uint64_t address) {
            return candidate.end <= address;
        });
    return range != ranges.end() && range->begin < end;
}

bool insert_published_code_range(std::vector<PublishedCodeRange>& ranges,
                                 PublishedCodeRange value) {
    try {
        const auto position = std::lower_bound(ranges.begin(), ranges.end(), value.begin,
            [](const PublishedCodeRange& range, uint64_t begin) {
                return range.begin < begin;
            });
        if ((position != ranges.begin() && std::prev(position)->end > value.begin) ||
            (position != ranges.end() && position->begin < value.end))
            return false;
        auto inserted = ranges.insert(position, value);
        auto current = inserted;
        if (current != ranges.begin()) {
            auto previous = std::prev(current);
            if (previous->end == current->begin &&
                previous->generation == current->generation &&
                previous->translated_end >= current->translated_begin) {
                previous->end = current->end;
                previous->translated_begin = std::min(
                    previous->translated_begin, current->translated_begin);
                previous->translated_end = std::max(
                    previous->translated_end, current->translated_end);
                current = ranges.erase(current);
                current = previous;
            }
        }
        const auto next = std::next(current);
        if (next != ranges.end() && current->end == next->begin &&
            current->generation == next->generation &&
            current->translated_end >= next->translated_begin) {
            current->end = next->end;
            current->translated_begin = std::min(
                current->translated_begin, next->translated_begin);
            current->translated_end = std::max(
                current->translated_end, next->translated_end);
            ranges.erase(next);
        }
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    }
}

bool mapping_backing_range(const Mapping& mapping, uintptr_t start, size_t length,
                          uint64_t& backing_start) {
    if (start < mapping.region.start || start - mapping.region.start > mapping.length ||
        length > mapping.length - (start - mapping.region.start))
        return false;
    const uint64_t displacement = static_cast<uint64_t>(start - mapping.region.start);
    if (mapping.jit_backing_offset >
            (std::numeric_limits<uint64_t>::max)() - displacement ||
        length > (std::numeric_limits<uint64_t>::max)() -
            (mapping.jit_backing_offset + displacement))
        return false;
    backing_start = mapping.jit_backing_offset + displacement;
    return true;
}

uint64_t advance_object_generation_for_range(uint64_t object_id, uint64_t invalidated_begin,
                                             uint64_t invalidated_length) {
    if (!object_id || invalidated_length >
        (std::numeric_limits<uint64_t>::max)() - invalidated_begin)
        return fail(22), 0;

    auto execution_gate = execution_gate_locked(object_id);
    if (!execution_gate) return fail(12), 0;
    CodeExecutionGatePause execution_pause(std::move(execution_gate));

    auto ranges_it = published_code_ranges.find(object_id);
    if (ranges_it == published_code_ranges.end()) {
        try {
            ranges_it = published_code_ranges.try_emplace(object_id).first;
        } catch (const std::bad_alloc&) {
            return fail(12), 0;
        }
    }
    auto& ranges = ranges_it->second;
    try {
        if (invalidated_length && !ranges.empty()) {
            const uint64_t invalidated_end = invalidated_begin + invalidated_length;
            const auto first = std::lower_bound(ranges.begin(), ranges.end(), invalidated_begin,
                [](const PublishedCodeRange& range, uint64_t begin) {
                    return range.end <= begin;
                });
            if (first != ranges.end() && first->begin < invalidated_end) {
                std::vector<PublishedCodeRange> updated_ranges;
                if (ranges.size() == (std::numeric_limits<size_t>::max)())
                    return fail(12), 0;
                updated_ranges.reserve(ranges.size() + 1);
                for (const auto& range : ranges) {
                    if (invalidated_end <= range.begin || range.end <= invalidated_begin) {
                        updated_ranges.push_back(range);
                        continue;
                    }
                    if (range.begin < invalidated_begin)
                        updated_ranges.push_back({range.begin, invalidated_begin,
                            range.generation, std::min(range.translated_begin, invalidated_begin),
                            std::min(range.translated_end, invalidated_begin)});
                    if (invalidated_end < range.end)
                        updated_ranges.push_back({invalidated_end, range.end,
                            range.generation, std::max(range.translated_begin, invalidated_end),
                            std::max(range.translated_end, invalidated_end)});
                }
                ranges = std::move(updated_ranges);
            }
        }
    } catch (const std::bad_alloc&) {
        return fail(12), 0;
    }

    const uint64_t generation =
        next_exec_generation.fetch_add(1, std::memory_order_relaxed);

    for (auto& [base, mapping] : mappings) {
        (void)base;
        if (mapping.jit_backing_object != object_id) continue;
        mapping.exec_generation = generation;
        bool has_published_bytes = false;
        if (mapping.jit_backing_offset <=
            (std::numeric_limits<uint64_t>::max)() - mapping.length) {
            const uint64_t mapping_end = mapping.jit_backing_offset + mapping.length;
            has_published_bytes = published_ranges_overlap(
                ranges_it->second, mapping.jit_backing_offset, mapping_end);
        }
        mapping.jit_published = has_published_bytes;
    }

    {
        const std::lock_guard trap_lock(dynamic_syscall_traps_mutex);
        for (auto trap_it = dynamic_syscall_traps.begin();
             trap_it != dynamic_syscall_traps.end();) {
            if (trap_it->second.object_id != object_id) {
                ++trap_it;
                continue;
            }
            const uintptr_t site = trap_it->first;
            auto mapping_it = mappings.upper_bound(site);
            if (mapping_it == mappings.begin()) {
                trap_it = dynamic_syscall_traps.erase(trap_it);
                continue;
            }
            --mapping_it;
            const auto& mapping = mapping_it->second;
            if (mapping.jit_backing_object != object_id || site < mapping.region.start ||
                site - mapping.region.start > mapping.length ||
                2 > mapping.length - (site - mapping.region.start)) {
                trap_it = dynamic_syscall_traps.erase(trap_it);
                continue;
            }
            const uint64_t displacement = static_cast<uint64_t>(site - mapping.region.start);
            if (mapping.jit_backing_offset >
                (std::numeric_limits<uint64_t>::max)() - displacement) {
                trap_it = dynamic_syscall_traps.erase(trap_it);
                continue;
            }
            const uint64_t backing_site = mapping.jit_backing_offset + displacement;
            const bool remains_published = backing_site <=
                (std::numeric_limits<uint64_t>::max)() - 2 &&
                object_range_is_published(object_id, backing_site, 2,
                                          trap_it->second.generation);
            if (remains_published) {
                ++trap_it;
            } else {
                trap_it = dynamic_syscall_traps.erase(trap_it);
            }
        }
    }
    return generation;
}

void discard_unmapped_code_object_ranges(uint64_t object_id) {
    if (!object_id) return;
    const bool still_mapped = std::ranges::any_of(mappings, [&](const auto& entry) {
        return entry.second.jit_backing_object == object_id;
    });
    if (!still_mapped) {
        published_code_ranges.erase(object_id);
        code_execution_gates.erase(object_id);
    }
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

bool register_dynamic_syscall_aliases_locked(const Mapping& new_mapping,
                                             uintptr_t executable_start,
                                             size_t executable_length) {
    uint64_t executable_backing_start = 0;
    if (!new_mapping.executable || !new_mapping.jit_backing_object ||
        !mapping_backing_range(new_mapping, executable_start, executable_length,
                               executable_backing_start) ||
        !currently_executable(executable_start, executable_length))
        return true;
    const uint64_t executable_backing_end = executable_backing_start + executable_length;

    const std::lock_guard trap_lock(dynamic_syscall_traps_mutex);
    std::vector<uintptr_t> inserted_sites;
    try {
        inserted_sites.reserve(dynamic_syscall_traps.size());
        const auto ranges = published_code_ranges.find(new_mapping.jit_backing_object);
        if (ranges == published_code_ranges.end()) return true;
        for (const auto& [source_site, trap] : dynamic_syscall_traps) {
            if (trap.object_id != new_mapping.jit_backing_object) continue;
            auto source_it = mappings.upper_bound(source_site);
            if (source_it == mappings.begin()) continue;
            --source_it;
            const auto& source = source_it->second;
            if (!source.executable || !source.jit_published ||
                source.jit_backing_object != trap.object_id ||
                source_site < source.region.start ||
                source_site - source.region.start > source.length ||
                2 > source.length - (source_site - source.region.start))
                continue;
            const uint64_t source_delta =
                static_cast<uint64_t>(source_site - source.region.start);
            if (source.jit_backing_offset >
                (std::numeric_limits<uint64_t>::max)() - source_delta)
                continue;
            const uint64_t backing_site = source.jit_backing_offset + source_delta;
            if (!std::ranges::any_of(ranges->second, [&](const PublishedCodeRange& range) {
                    return range.generation == trap.generation &&
                        range.begin <= backing_site && backing_site <=
                            (std::numeric_limits<uint64_t>::max)() - 2 &&
                        backing_site + 2 <= range.end;
                }) || backing_site < executable_backing_start ||
                backing_site > executable_backing_end ||
                2 > executable_backing_end - backing_site)
                continue;
            const uintptr_t alias_site = executable_start +
                static_cast<uintptr_t>(backing_site - executable_backing_start);
            if (alias_site == source_site) continue;
            const auto [entry, inserted] = dynamic_syscall_traps.emplace(
                alias_site, DynamicSyscallTrap{new_mapping.jit_backing_object,
                                               trap.generation});
            (void)entry;
            if (inserted) inserted_sites.push_back(alias_site);
        }
    } catch (const std::bad_alloc&) {
        for (const auto site : inserted_sites) dynamic_syscall_traps.erase(site);
        return false;
    }
    return true;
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
        retire_dynamic_syscall_traps(requested, rounded);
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
        if (protection & PROT_EXEC) {
            auto* mutable_reservation = const_cast<Mapping*>(reservation);
            mutable_reservation->jit_published = false;
            bump_exec_generation(*mutable_reservation);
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

        if (existing->second.jit_backing_object) {
            if (object_has_published_bytes_outside_range(
                    existing->second.jit_backing_object,
                    static_cast<uint64_t>(offset), rounded))
                return map_failure(16);
            if (!advance_object_generation_for_range(
                    existing->second.jit_backing_object,
                    static_cast<uint64_t>(offset), rounded))
                return map_failure(errno ? errno : 12);
            if (!restore_object_writable_aliases(existing->second.jit_backing_object))
                return map_failure(13);
        } else {
            retire_dynamic_syscall_traps(requested, rounded);
            existing->second.jit_published = false;
            bump_exec_generation(existing->second);
        }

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
        auto [mapped, inserted] = mappings.emplace(
            reinterpret_cast<uintptr_t>(result), std::move(mapping));
        if (!inserted) {
            release(mapped->second);
            close_mapping_file(mapped->second);
            mappings.erase(mapped);
            return map_failure(12);
        }
        if (!register_dynamic_syscall_aliases_locked(
                mapped->second, mapped->second.region.start, mapped->second.length)) {
            release(mapped->second);
            close_mapping_file(mapped->second);
            mappings.erase(mapped);
            return map_failure(12);
        }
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
        retire_dynamic_syscall_traps(start + new_length, old_length - new_length);
        mapping.length = new_length;
        mapping.region.end = start + new_length;
        if (mapping.executable && !mapping.jit_backing_object)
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
        if (mapping.executable && mapping.jit_backing_object &&
            !advance_object_generation_for_range(mapping.jit_backing_object, 0, 0)) {
            VirtualFree(bytes + old_length, new_length - old_length, MEM_DECOMMIT);
            return map_failure(errno ? errno : 12);
        }
        mapping.length = new_length;
        mapping.region.end = start + new_length;
        if (mapping.executable && !mapping.jit_backing_object)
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
         !FlushInstructionCache(GetCurrentProcess(), replacement, new_length))) {
        const auto error = GetLastError();
        VirtualFree(replacement, 0, MEM_RELEASE);
        return map_failure(memory_error(error));
    }
    if (mapping.executable && mapping.jit_backing_object &&
        !advance_object_generation_for_range(mapping.jit_backing_object, 0, 0)) {
        const auto error = errno;
        VirtualFree(replacement, 0, MEM_RELEASE);
        return map_failure(error ? error : 12);
    }
    if (!release(mapping)) {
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
    if (node.mapped().executable && !node.mapped().jit_backing_object)
        bump_exec_generation(node.mapped());
    relocate_dynamic_syscall_traps(start, old_length, node.key(),
                                   node.mapped().jit_backing_object);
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
        if (mapping.executable && mapping.jit_backing_object &&
            !advance_object_generation_for_range(mapping.jit_backing_object, 0, 0))
            return fail(errno ? errno : 12);
        if (!VirtualFree(address, rounded, MEM_DECOMMIT))
            return fail(memory_error(GetLastError()));
        retire_dynamic_syscall_traps(start, rounded);
        auto node = mappings.extract(entry);
        node.key() = start + rounded;
        node.mapped().length -= rounded;
        node.mapped().region.start += rounded;
        node.mapped().region.offset += rounded;
        node.mapped().jit_backing_offset += rounded;
        if (node.mapped().executable && !node.mapped().jit_backing_object)
            bump_exec_generation(node.mapped());
        mappings.insert(std::move(node));
        return 0;
    }
    if (offset) {
        if (mapping.section) return fail(95);
        if (mapping.executable && mapping.jit_backing_object &&
            !advance_object_generation_for_range(mapping.jit_backing_object, 0, 0))
            return fail(errno ? errno : 12);
        if (!VirtualFree(address, rounded, MEM_DECOMMIT)) return fail(memory_error(GetLastError()));
        retire_dynamic_syscall_traps(start, rounded);
        // The host reservation remains until the guest unmaps the surviving prefix.
        mapping.length = offset;
        mapping.region.end = start;
        if (mapping.executable && !mapping.jit_backing_object)
            bump_exec_generation(mapping);
        return 0;
    }
    if (mapping.executable && currently_executable(start, rounded) &&
        mapping.jit_backing_object &&
        !advance_object_generation_for_range(mapping.jit_backing_object, 0, 0))
        return fail(errno ? errno : 12);
    if (!release(mapping)) return fail(memory_error(GetLastError()));
    Mapping released = std::move(mapping);
    retire_dynamic_syscall_traps(reinterpret_cast<uintptr_t>(released.region.start),
                                 released.length);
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
            uint64_t backing_start = 0;
            if (!mapping_backing_range(*mapping, start, rounded, backing_start))
                return fail(75);
            if (object_has_published_bytes_outside_range(
                    mapping->jit_backing_object, backing_start, rounded))
                return fail(16);
            if (!advance_object_generation_for_range(mapping->jit_backing_object,
                                                      backing_start, rounded))
                return fail(errno ? errno : 75);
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
        if (mapping->jit_backing_object) {
            uint64_t backing_start = 0;
            if (!mapping_backing_range(*mapping, start, rounded, backing_start))
                return fail(75);
            if (object_range_is_fully_published(mapping->jit_backing_object, backing_start,
                                               rounded)) {
                DWORD old_protection = 0;
                if (!VirtualProtect(address, rounded,
                                    page_protection(protection, mapping->copy),
                                    &old_protection))
                    return fail(memory_error(GetLastError()));
                if (!register_dynamic_syscall_aliases_locked(*mapping, start, rounded)) {
                    DWORD ignored = 0;
                    VirtualProtect(address, rounded, old_protection, &ignored);
                    return fail(12);
                }
                return 0;
            }
        }
        auto* mutable_mapping = const_cast<Mapping*>(mapping);
        if (!publish_guest_code_locked(*mutable_mapping, start, rounded, rounded, false, true,
                                       page_protection(protection, mapping->copy)))
            return -1;
        return 0;
    }
    if (will_be_executable && !was_executable &&
        !FlushInstructionCache(GetCurrentProcess(), address, rounded))
        return fail(memory_error(GetLastError()));
    if (mapping->executable && was_executable != will_be_executable &&
        !generation_invalidated) {
        if (mapping->jit_backing_object) {
            uint64_t backing_start = 0;
            if (!mapping_backing_range(*mapping, start, rounded, backing_start))
                return fail(75);
            if (!advance_object_generation_for_range(mapping->jit_backing_object,
                                                      backing_start, rounded))
                return fail(errno ? errno : 75);
        } else {
            auto* mutable_mapping = const_cast<Mapping*>(mapping);
            bump_exec_generation(*mutable_mapping);
        }
        generation_invalidated = true;
    }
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
    // MS_INVALIDATE discards cached views of the range: content may differ.
    if ((flags & MS_INVALIDATE) && mapping->executable) {
        if (mapping->jit_backing_object) {
            uint64_t backing_start = 0;
            if (!mapping_backing_range(*mapping, start, rounded, backing_start))
                return fail(75);
            if (object_has_published_bytes_outside_range(
                    mapping->jit_backing_object, backing_start, rounded))
                return fail(16);
            if (!advance_object_generation_for_range(mapping->jit_backing_object,
                                                      backing_start, rounded))
                return fail(errno ? errno : 75);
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
            uint64_t backing_start = 0;
            if (!mapping_backing_range(*mapping, start, rounded, backing_start))
                return fail(75);
            if (object_has_published_bytes_outside_range(
                    mapping->jit_backing_object, backing_start, rounded))
                return fail(16);
            if (!advance_object_generation_for_range(mapping->jit_backing_object,
                                                      backing_start, rounded))
                return fail(errno ? errno : 75);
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

bool translate_guest_code_locked(uintptr_t start, size_t instruction_length,
                                 void* writable_alias,
                                 DynamicTranslationContext& context) {
    const auto translator = guest_jit_translator.load(std::memory_order_acquire);
    if (!translator) return fail(95), false;
    if (!writable_alias) return fail(13), false;
    if (active_translation_context) return fail(35), false;
    active_translation_context = &context;
    int result = -1;
    try {
        result = translator(reinterpret_cast<void*>(start), writable_alias,
                            instruction_length);
    } catch (...) {
        active_translation_context = nullptr;
        return fail(95), false;
    }
    active_translation_context = nullptr;
    if (result != 0)
        return fail(95), false;
    return true;
}

uint64_t publish_guest_code_locked(Mapping& mapping, uintptr_t start, size_t length,
                                   size_t instruction_length, bool require_executable,
                                   bool apply_final_protection, DWORD final_protection,
                                   bool seal_writable_aliases,
                                   bool force_retranslation) {
    if (!mapping.executable || !length || !instruction_length ||
        instruction_length > length ||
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
    const size_t previously_translated_prefix = mapping.jit_backing_object &&
        !force_retranslation
        ? object_translated_prefix_length(mapping.jit_backing_object, backing_start, length)
        : 0;

    if (!currently_readable(start, length)) return fail(13), 0;

    uint64_t publication_generation = 0;
    if (mapping.jit_backing_object) {
        publication_generation = advance_object_generation_for_range(
            mapping.jit_backing_object, backing_start, length);
        if (!publication_generation) return 0;
    } else {
        mapping.jit_published = false;
        bump_exec_generation(mapping);
        publication_generation = mapping.exec_generation;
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

    if (mapping.jit_backing_object) {
        const auto translated_suffix_start = backing_start + previously_translated_prefix;
        const auto translated_suffix_length = length - previously_translated_prefix;
        if (previously_translated_prefix)
            retag_dynamic_syscall_traps(mapping.jit_backing_object, backing_start,
                previously_translated_prefix, publication_generation);
        if (translated_suffix_length)
            retire_dynamic_syscall_traps(mapping.jit_backing_object,
                translated_suffix_start, translated_suffix_length);
    } else {
        retire_dynamic_syscall_traps(start, length);
    }

    DynamicTranslationContext translation_context{
        start + previously_translated_prefix,
        instruction_length - (std::min)(instruction_length, previously_translated_prefix),
        mapping.jit_backing_object, backing_start + previously_translated_prefix, {}};

    const auto rollback = [&](int error) -> uint64_t {
        for (const auto site : translation_context.syscall_sites)
            retire_dynamic_syscall_traps(site, 2);
        if (mapping.jit_backing_object)
            retire_dynamic_syscall_traps(mapping.jit_backing_object, backing_start, length);
        if (seal_writable_aliases && mapping.jit_backing_object &&
            !restore_object_writable_aliases(mapping.jit_backing_object))
            return fail(13), 0;
        if (!currently_writable(reinterpret_cast<uintptr_t>(writable_alias), length))
            return fail(13), 0;
        std::memcpy(writable_alias, original.data(), length);
        if (!FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(start), length))
            return fail(memory_error(GetLastError())), 0;
        return fail(error), 0;
    };

    if (translation_context.instruction_length &&
        !translate_guest_code_locked(translation_context.start,
            translation_context.instruction_length,
            static_cast<unsigned char*>(writable_alias) + previously_translated_prefix,
            translation_context)) {
        const int translation_error = errno ? errno : 95;
        return rollback(translation_error);
    }
    if (seal_writable_aliases && mapping.jit_backing_object &&
        !seal_object_writable_aliases(mapping.jit_backing_object, backing_start, length))
        return rollback(13);
    if (!FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(start), length))
        return rollback(memory_error(GetLastError()));

    if (apply_final_protection) {
        DWORD ignored = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(start), length, final_protection, &ignored))
            return rollback(memory_error(GetLastError()));
    }

    if (mapping.jit_backing_object) {
        const auto published_ranges = published_code_ranges.find(
            mapping.jit_backing_object);
        if (published_ranges == published_code_ranges.end()) return rollback(22);
        try {
            if (!insert_published_code_range(published_ranges->second,
                {backing_start, backing_start + length, publication_generation,
                 backing_start, backing_start + (std::max)(instruction_length,
                     previously_translated_prefix)}))
                return rollback(22);
        } catch (const std::bad_alloc&) {
            return rollback(12);
        }
        for (auto& [base, alias] : mappings) {
            (void)base;
            if (alias.jit_backing_object == mapping.jit_backing_object)
                alias.jit_published = true;
        }
        commit_dynamic_syscall_traps(translation_context, publication_generation);
        return publication_generation;
    }
    mapping.jit_published = true;
    commit_dynamic_syscall_traps(translation_context, publication_generation);
    return publication_generation;
}

} // namespace

extern "C" BIONIC_API int winand_guest_jit_record_syscall_site(size_t instruction_offset) {
    auto* context = active_translation_context;
    if (!context || instruction_offset > context->instruction_length ||
        context->instruction_length - instruction_offset < 2 ||
        instruction_offset > (std::numeric_limits<uintptr_t>::max)() - context->start)
        return fail(22);
    if (!ensure_dynamic_syscall_handler()) return fail(5);
    const uintptr_t source_site = context->start + instruction_offset;
    const size_t old_site_count = context->syscall_sites.size();
    std::vector<uintptr_t> sites;
    try {
        sites.push_back(source_site);
        if (context->object_id) {
            const uint64_t backing_site = context->backing_start + instruction_offset;
            for (const auto& [base, mapping] : mappings) {
                (void)base;
                if (mapping.jit_backing_object != context->object_id ||
                    mapping.jit_backing_offset >
                        (std::numeric_limits<uint64_t>::max)() - mapping.length)
                    continue;
                const uint64_t mapping_end = mapping.jit_backing_offset + mapping.length;
                if (backing_site < mapping.jit_backing_offset ||
                    backing_site > mapping_end || 2 > mapping_end - backing_site)
                    continue;
                const uintptr_t alias_site = mapping.region.start +
                    static_cast<uintptr_t>(backing_site - mapping.jit_backing_offset);
                if (alias_site == source_site || !mapping.executable ||
                    !currently_executable(alias_site, 2))
                    continue;
                sites.push_back(alias_site);
            }
        }
        context->syscall_sites.reserve(old_site_count + sites.size());
        const std::lock_guard lock(dynamic_syscall_traps_mutex);
        for (const auto site : sites) {
            const auto [entry, inserted] = dynamic_syscall_traps.emplace(
                site, DynamicSyscallTrap{context->object_id, 0});
            (void)entry;
            if (!inserted) {
                for (size_t index = old_site_count;
                     index < context->syscall_sites.size(); ++index)
                    dynamic_syscall_traps.erase(context->syscall_sites[index]);
                context->syscall_sites.resize(old_site_count);
                return fail(22);
            }
            context->syscall_sites.push_back(site);
        }
    } catch (const std::bad_alloc&) {
        const std::lock_guard lock(dynamic_syscall_traps_mutex);
        for (size_t index = old_site_count; index < context->syscall_sites.size(); ++index)
            dynamic_syscall_traps.erase(context->syscall_sites[index]);
        context->syscall_sites.resize(old_site_count);
        return fail(12);
    }
    return 0;
}

extern "C" BIONIC_API void winand_guest_jit_set_translator(GuestJitTranslator translator) {
    guest_jit_translator.store(translator, std::memory_order_release);
}

namespace {

bool trace_guest_jit_publication() noexcept {
    static const bool enabled =
        ::GetEnvironmentVariableA("WINAND_WUGE_TRACE_PUBLICATION", nullptr, 0) != 0;
    return enabled;
}

void report_guest_jit_publication(void* code, size_t allocation_length,
                                  size_t instruction_length, uint64_t generation,
                                  int error) noexcept {
    if (!trace_guest_jit_publication()) return;
    static std::atomic<uint64_t> reports{0};
    const auto sequence = reports.fetch_add(1, std::memory_order_relaxed);
    if (sequence >= 64) return;
    std::fprintf(stderr,
        "[WinAnd WUGE publication] seq=%llu code=%p allocation=%zu instructions=%zu "
        "generation=%llu errno=%d\n",
        static_cast<unsigned long long>(sequence), code, allocation_length,
        instruction_length, static_cast<unsigned long long>(generation), error);
}

uint64_t publish_guest_jit_code(void* code, size_t length,
                                size_t instruction_length) {
    constexpr size_t max_publication_size = 16 * 1024 * 1024;
    if (!length || length > max_publication_size || !instruction_length ||
        instruction_length > length)
        return fail(7), 0;
    std::lock_guard lock(mapping_mutex);
    const auto start = reinterpret_cast<uintptr_t>(code);
    auto* mapping = code ? mapping_for_code_range_locked(start, length) : nullptr;
    if (!mapping) return fail(22), 0;
    const auto displacement = static_cast<uint64_t>(start - mapping->region.start);
    if (mapping->executable && currently_executable(start, length) &&
        mapping->jit_backing_offset <=
        (std::numeric_limits<uint64_t>::max)() - displacement) {
        const auto backing_start = mapping->jit_backing_offset + displacement;
        if (const auto generation = object_range_generation_with_translated_prefix(
                mapping->jit_backing_object, backing_start, length, instruction_length)) {
            report_guest_jit_publication(code, length, instruction_length,
                                         generation, 0);
            return generation;
        }
    }
    const auto generation = publish_guest_code_locked(
        *mapping, start, length, instruction_length, true, false, 0);
    report_guest_jit_publication(code, length, instruction_length, generation,
                                 generation ? 0 : errno);
    return generation;
}

} // namespace

extern "C" BIONIC_API uint64_t winand_guest_jit_publish(void* code, size_t length) {
    return publish_guest_jit_code(code, length, length);
}

extern "C" BIONIC_API uint64_t winand_guest_jit_publish_code(
    void* code, size_t allocation_length, size_t instruction_length) {
    return publish_guest_jit_code(code, allocation_length, instruction_length);
}

extern "C" BIONIC_API uint64_t winand_guest_jit_publish_producer_code(
    void* code, size_t allocation_length, size_t instruction_length) {
    constexpr size_t max_publication_size = 16 * 1024 * 1024;
    if (!code || !allocation_length || allocation_length > max_publication_size ||
        !instruction_length || instruction_length > allocation_length)
        return fail(7), 0;
    std::lock_guard lock(mapping_mutex);
    const auto start = reinterpret_cast<uintptr_t>(code);
    auto* mapping = mapping_for_code_range_locked(start, allocation_length);
    if (!mapping || !mapping->executable || !currently_executable(start, allocation_length))
        return fail(13), 0;
    // The caller owns a runtime publication boundary: this range has not yet
    // been exposed as a method entrypoint, and code-cache reuse is serialized
    // by that runtime. Keep its writable alias available for future allocations.
    return publish_guest_code_locked(*mapping, start, allocation_length,
        instruction_length, true, false, 0, false, true);
}

extern "C" BIONIC_API uint64_t winand_guest_jit_invalidate(void* code, size_t length) {
    std::lock_guard lock(mapping_mutex);
    const auto start = reinterpret_cast<uintptr_t>(code);
    auto* source = code ? mapping_for_code_range_locked(start, length) : nullptr;
    if (!source) return 0;
    if (!source->jit_backing_object) {
        if (!source->executable) return 0;
        retire_dynamic_syscall_traps(start, length);
        bump_exec_generation(*source);
        source->jit_published = false;
        return source->exec_generation;
    }

    const uint64_t displacement = static_cast<uint64_t>(start - source->region.start);
    if (source->jit_backing_offset >
            (std::numeric_limits<uint64_t>::max)() - displacement)
        return fail(75), 0;
    const uint64_t backing_begin = source->jit_backing_offset + displacement;
    // VirtualProtect is page-granular and the current alias bookkeeping seals
    // ranges for a complete backing object. Reopening those aliases while any
    // other published range remains would expose unrelated code to writes.
    // Until page-scoped alias transactions are available, fail closed unless
    // this invalidation retires every published byte in the object.
    if (object_has_published_bytes_outside_range(source->jit_backing_object,
                                                  backing_begin, length))
        return fail(16), 0;
    const auto generation = advance_object_generation_for_range(
        source->jit_backing_object, backing_begin, length);
    if (!generation) return 0;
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
    const auto range_generation = object_range_generation(
        mapping->jit_backing_object, backing_offset, length);
    if (!range_generation) return fail(22);
    identity->object_id = mapping->jit_backing_object;
    identity->backing_offset = backing_offset;
    identity->object_generation = range_generation;
    return 0;
}

extern "C" BIONIC_API int winand_guest_jit_acquire(const void* code, size_t length,
    const winand_guest_code_identity* expected_identity,
    winand_guest_code_lease* lease) {
    if (!code || !length || !expected_identity || !lease) return fail(22);
    if (lease->opaque) return fail(16);

    const auto start = reinterpret_cast<uintptr_t>(code);
    std::lock_guard lock(mapping_mutex);
    const auto* mapping = mapping_for_code_range_locked(start, length);
    if (!mapping || !mapping->executable || !mapping->exec_generation ||
        !mapping->jit_published || !currently_executable(start, length) ||
        !mapping->jit_backing_object)
        return fail(22);

    const auto displacement = static_cast<uint64_t>(start - mapping->region.start);
    if (mapping->jit_backing_offset >
        (std::numeric_limits<uint64_t>::max)() - displacement)
        return fail(75);
    const uint64_t backing_offset = mapping->jit_backing_offset + displacement;
    const auto range_generation = object_range_generation(
        mapping->jit_backing_object, backing_offset, length);
    if (!range_generation) return fail(22);
    if (expected_identity->object_id != mapping->jit_backing_object ||
        expected_identity->backing_offset != backing_offset ||
        expected_identity->object_generation != range_generation)
        return fail(11);

    auto gate = execution_gate_locked(mapping->jit_backing_object);
    if (!gate) return fail(12);
    std::unique_ptr<ActiveCodeExecution> active(
        new (std::nothrow) ActiveCodeExecution(gate));
    if (!active) return fail(12);
    if (!gate->acquire()) return fail(11);

    active->active = true;
    lease->opaque = active.release();
    return 0;
}

extern "C" BIONIC_API void winand_guest_jit_release(winand_guest_code_lease* lease) {
    if (!lease || !lease->opaque) return;
    auto* active = static_cast<ActiveCodeExecution*>(lease->opaque);
    lease->opaque = nullptr;
    delete active;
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
    return object_range_generation(alias_mapping->jit_backing_object,
        alias_mapping->jit_backing_offset + alias_relative, length);
}
