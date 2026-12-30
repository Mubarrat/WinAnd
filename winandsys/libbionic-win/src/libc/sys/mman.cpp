#include <Windows.h>
#include <Psapi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <memory>
#include <new>
#include <span>
#include <utility>
#include <unordered_map>
#include <vector>

#include "libc/fcntl.h"
#include "libc/sys/mman.h"
#include "libc/vfs/mapping.h"
#include "libc/errno.h"
#include "libc/tls.h"
#include "libc/link.h"
#include "libc/guest_code_identity.h"
#include "winand/mapped_image.h"
#include "winand/guest_syscall.h"
#include "libc/code_execution_gate.h"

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

struct GuestProtectionRange {
    size_t begin;
    size_t end;
    int protection;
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
    // Host protections strip execute, so preserve guest permissions per range.
    std::vector<GuestProtectionRange> guest_protections;
};

struct PublishedCodeRange {
    uint64_t begin;
    uint64_t end;
    uint64_t generation;
    uint64_t translated_begin;
    uint64_t translated_end;
    std::shared_ptr<struct ShadowCode> shadow;
};

using PublishedCodeRanges = std::map<uint64_t, PublishedCodeRange>;

struct ShadowCode {
    winand_guest_control_flow_dispatcher image_dispatcher = nullptr;
    void* address = nullptr;
	bool decommit_on_release = false;
    size_t length = 0;
    size_t registered_length = 0;
    size_t source_instruction_length = 0;
    uintptr_t source_guest_begin = 0;
    uint64_t source_backing_begin = 0;
    std::vector<winand_guest_pc_map_entry> pc_map;
    std::vector<size_t> instruction_entries;
    std::vector<char> unwind_frame;
    size_t unwind_fde_offset = 0;
    size_t unwind_length = 0;
    std::vector<uintptr_t> syscall_sites;
    std::vector<uintptr_t> control_flow_sites;
    std::vector<unsigned char> source_bytes;
    ~ShadowCode();
};

using bionic::libc::CodeExecutionGate;

struct SealedWritePage {
    uint64_t object_id = 0;
    DWORD writable_protection = 0;
    std::shared_ptr<CodeExecutionGate> gate;
};

struct ActiveCodeExecution {
    ActiveCodeExecution(std::shared_ptr<CodeExecutionGate> value,
                        uintptr_t guest, size_t range_length,
                        std::shared_ptr<ShadowCode> shadow_owner,
                        uint64_t object, uint64_t backing_offset,
                        uint64_t source_generation, uint64_t gate_generation)
        : gate(std::move(value)), guest_begin(guest), length(range_length),
          shadow(std::move(shadow_owner)),
          source_object_id(object), source_backing_offset(backing_offset),
          source_generation(source_generation), gate_generation(gate_generation),
          owner_thread(::GetCurrentThreadId()) {}
    ~ActiveCodeExecution() { if (active) gate->release(); }

    std::shared_ptr<CodeExecutionGate> gate;
    uintptr_t guest_begin;
    size_t length;
    std::shared_ptr<ShadowCode> shadow;
    uint64_t source_object_id;
    uint64_t source_backing_offset;
    uint64_t source_generation;
    uint64_t gate_generation;
    DWORD owner_thread;
    ActiveCodeExecution* previous_active = nullptr;
    bool entered = false;
    bool active = false;
    bool guest_root_returned = false;
    ActiveCodeExecution* nested_generation_parent = nullptr;
};

struct GuestCallExecution {
    winand_guest_code_lease lease{};
    GuestCallExecution* previous = nullptr;
    uintptr_t guest_return_pc = 0;
    DWORD owner_thread = 0;
    HMODULE native_module = nullptr;
    bool guest_call = false;
    // Exact ELF imports registered by the owning image are native host
    // entrypoints, not guest addresses. They still participate in the
    // host-to-guest call-depth stack so scoped cleanup remains LIFO, but do
    // not acquire a guest shadow lease.
    bool native_host = false;
    bool guest_root_returned = false;
};

bool map_guest_offset_to_shadow(const std::vector<winand_guest_pc_map_entry>& pc_map,
                                size_t guest_offset, size_t& shadow_offset) noexcept {
    // Publication validates contiguous offsets. A zero-length continuation
    // shares the next instruction's guest offset, so select the last match.
    const auto after = std::ranges::upper_bound(pc_map, guest_offset, {},
        &winand_guest_pc_map_entry::guest_offset);
    if (after == pc_map.begin()) return false;
    const auto& entry = *std::prev(after);
    const size_t within = guest_offset - entry.guest_offset;
    if (within >= entry.guest_length || (within && !entry.linear)) return false;
    shadow_offset = entry.shadow_offset + within;
    return true;
}

bool map_shadow_offset_to_guest(const std::vector<winand_guest_pc_map_entry>& pc_map,
                                size_t shadow_offset, size_t& guest_offset) noexcept {
    const auto after = std::ranges::upper_bound(pc_map, shadow_offset, {},
        &winand_guest_pc_map_entry::shadow_offset);
    if (after == pc_map.begin()) return false;
    const auto& entry = *std::prev(after);
    const size_t within = shadow_offset - entry.shadow_offset;
    if (within >= entry.shadow_length) return false;
    guest_offset = entry.guest_offset + (entry.linear ? within : 0);
    return true;
}

bool map_backing_offset_to_shadow(const ShadowCode& shadow, uint64_t backing_offset,
                                  size_t& shadow_offset) noexcept {
    if (backing_offset < shadow.source_backing_begin) return false;
    const uint64_t relative = backing_offset - shadow.source_backing_begin;
    if (relative > SIZE_MAX) return false;
    return map_guest_offset_to_shadow(shadow.pc_map,
        static_cast<size_t>(relative), shadow_offset);
}

thread_local ActiveCodeExecution* active_guest_code_execution = nullptr;
thread_local GuestCallExecution* active_guest_call_execution = nullptr;

struct PendingShadowUnwindInfo {
    uintptr_t guest_begin = 0;
    std::vector<char> frame;
    size_t fde_offset = 0;
    bool active = false;
};
thread_local PendingShadowUnwindInfo pending_shadow_unwind_info;

bool validate_shadow_unwind_frame(std::span<const char> frame, size_t fde_offset,
        uintptr_t shadow_begin, size_t translated_size, size_t& unwind_length) noexcept {
    unwind_length = 0;
    if (!shadow_begin || !translated_size || frame.size() < 16 ||
        frame.size() > 16 * 1024 * 1024 || fde_offset >= frame.size() ||
        fde_offset > frame.size() - 25) return false;
    const auto read_u32 = [&](size_t offset) -> uint32_t {
        uint32_t value = 0;
        for (unsigned index = 0; index < 4; ++index)
            value |= uint32_t(static_cast<unsigned char>(frame[offset + index])) <<
                (index * 8);
        return value;
    };
    const auto fde_length = read_u32(fde_offset);
    if (fde_length < 21 || fde_length > frame.size() - fde_offset - 4)
        return false;
    const auto cie_pointer_field = fde_offset + 4;
    const auto cie_delta = read_u32(cie_pointer_field);
    if (!cie_delta || cie_delta > cie_pointer_field) return false;
    const auto cie_offset = cie_pointer_field - cie_delta;
    if (cie_offset > frame.size() - 12 || read_u32(cie_offset) < 8 ||
        read_u32(cie_offset) > frame.size() - cie_offset - 4 ||
        read_u32(cie_offset + 4) != 0 ||
        static_cast<unsigned char>(frame[cie_offset + 8]) != 3 ||
        frame[cie_offset + 9] != 'z' || frame[cie_offset + 10] != 'R' ||
        frame[cie_offset + 11] != '\0') return false;
    const auto cie_end = cie_offset + 4 + read_u32(cie_offset);
    if (cie_end != fde_offset || cie_end > frame.size()) return false;
    const auto read_uleb = [&](size_t& cursor, size_t end, uint64_t& value) {
        value = 0;
        for (unsigned shift = 0; shift < 64; shift += 7) {
            if (cursor >= end) return false;
            const auto byte = static_cast<unsigned char>(frame[cursor++]);
            if (shift == 63 && (byte & 0xfe)) return false;
            value |= uint64_t(byte & 0x7f) << shift;
            if (!(byte & 0x80)) return true;
        }
        return false;
    };
    const auto read_sleb = [&](size_t& cursor, size_t end) {
        for (unsigned shift = 0; shift < 64; shift += 7) {
            if (cursor >= end) return false;
            const auto byte = static_cast<unsigned char>(frame[cursor++]);
            if (shift == 63 && byte != 0 && byte != 0x7f) return false;
            if (!(byte & 0x80)) return true;
        }
        return false;
    };
    size_t cie_cursor = cie_offset + 12;
    uint64_t encoded_value = 0;
    if (!read_uleb(cie_cursor, cie_end, encoded_value) || !encoded_value ||
        !read_sleb(cie_cursor, cie_end) ||
        !read_uleb(cie_cursor, cie_end, encoded_value) ||
        !read_uleb(cie_cursor, cie_end, encoded_value) || encoded_value != 1 ||
        cie_cursor >= cie_end || static_cast<unsigned char>(frame[cie_cursor++]) != 0)
        return false;
    const auto fde_end = fde_offset + 4 + fde_length;
    if (fde_end != frame.size() - 4 || read_u32(fde_end) != 0) return false;
    const auto read_u64 = [&](size_t offset) -> uint64_t {
        uint64_t value = 0;
        for (unsigned index = 0; index < 8; ++index)
            value |= uint64_t(static_cast<unsigned char>(frame[offset + index])) <<
                (index * 8);
        return value;
    };
    if (read_u64(fde_offset + 8) != shadow_begin ||
        !read_u64(fde_offset + 16) ||
        read_u64(fde_offset + 16) > translated_size ||
        static_cast<unsigned char>(frame[fde_offset + 24]) != 0) return false;
    unwind_length = static_cast<size_t>(read_u64(fde_offset + 16));
    return true;
}

class CodeExecutionGatePause {
public:
    explicit CodeExecutionGatePause(std::shared_ptr<CodeExecutionGate> gate,
                                    bool wait_for_executions = true)
        : gate_(std::move(gate)), owner_(wait_for_executions
              ? gate_->close_and_wait() : gate_->close_and_preserve_active()) {}
    ~CodeExecutionGatePause() { if (owner_) gate_->reopen(); }
    bool acquired() const noexcept { return owner_; }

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

struct StaticImageCodeRange {
    uintptr_t begin;
    uintptr_t end;
    uint64_t backing_begin;
    // Immutable registration-time source snapshot. Static shadows may only
    // publish while the guest image still matches this authoritative source.
    std::vector<unsigned char> source_bytes;
};

struct StaticUnwindProgram {
    uintptr_t begin = 0;
    uintptr_t end = 0;
    uint64_t code_alignment = 0;
    int64_t data_alignment = 0;
    uint64_t return_register = 0;
    std::shared_ptr<const std::vector<char>> cie_instructions;
    std::span<const char> cie_bytes;
    std::span<const char> mapped_fde;
    size_t fde_instruction_offset = 0;
    size_t fde_instruction_size = 0;
    bool has_personality_augmentation = false;
    bool has_lsda_encoding = false;
    bool has_fde_augmentation = false;
    bool has_signal_frame = false;
    bool has_legacy_eh_augmentation = false;
};

struct StaticGuestImage {
    uintptr_t base;
    uint64_t object_id;
    uint64_t generation;
    std::vector<bionic::vfs::MappingRegion> regions;
    std::map<uintptr_t, StaticImageCodeRange> code_ranges;
    std::vector<StaticUnwindProgram> unwind_programs;
    // FDE instruction streams are stored in one immutable allocation per
    // image. A per-FDE std::vector caused thousands of small heap allocations
    // while restoring large Android libraries (libart, ICU, HarfBuzz, etc.).
    std::shared_ptr<const std::vector<char>> unwind_fde_storage;
    std::shared_ptr<const void> unwind_mapping_owner;
};

struct StaticGuestCodeRangeRef {
    const void* image_base;
    StaticImageCodeRange* range;
};

std::mutex mapping_mutex;
std::map<uintptr_t, Mapping> mappings;
// ShadowCode destructors erase their trap records, so trap registries must be
// initialized before (and destroyed after) the published shadow registry.
struct DynamicSyscallTrap {
    uint64_t object_id;
    uint64_t backing_offset;
    uint64_t generation;
};
std::mutex dynamic_syscall_traps_mutex;
std::map<uintptr_t, DynamicSyscallTrap> dynamic_syscall_traps;
struct DynamicControlFlowTrap {
    uint64_t object_id;
    uint64_t backing_offset;
    uint64_t generation;
    size_t source_offset;
    size_t instruction_length;
    uint8_t kind;
};
std::mutex dynamic_control_flow_traps_mutex;
std::map<uintptr_t, DynamicControlFlowTrap> dynamic_control_flow_traps;
std::atomic<winand_guest_control_flow_dispatcher> guest_control_flow_dispatcher{nullptr};
// Must outlive published_code_ranges because ShadowCode destructors remove
// their unwind index entries while the published registry is being destroyed.
std::mutex published_unwind_ranges_mutex;
std::map<uintptr_t, std::weak_ptr<ShadowCode>> published_unwind_ranges;
std::map<uint64_t, PublishedCodeRanges> published_code_ranges;
std::map<uint64_t, std::shared_ptr<CodeExecutionGate>> code_execution_gates;
std::mutex sealed_write_pages_mutex;
std::map<uintptr_t, SealedWritePage> sealed_write_pages;
std::map<const void*, StaticGuestImage> loaded_images;
std::map<uintptr_t, StaticGuestCodeRangeRef> static_guest_code_ranges;
std::map<std::pair<uint64_t, uint64_t>, int64_t> deferred_file_truncates;
using GuestJitTranslator = winand_guest_jit_translator;
std::atomic<GuestJitTranslator> guest_jit_translator{nullptr};
const SYSTEM_INFO& system_info();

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

bool register_sealed_write_page_range(const Mapping& mapping,
                                      const SealedProtection& range) {
    if (!mapping.jit_backing_object || !range.address || !range.length) return false;
    const uintptr_t page_size = system_info().dwPageSize;
    const auto begin = reinterpret_cast<uintptr_t>(range.address);
    if (!page_size || (page_size & (page_size - 1)) ||
        begin > UINTPTR_MAX - range.length)
        return false;
    const auto end = begin + range.length;
    auto gate = execution_gate_locked(mapping.jit_backing_object);
    if (!gate) return false;

    std::vector<uintptr_t> inserted;
    try {
        inserted.reserve(range.length / page_size +
                         static_cast<size_t>(range.length % page_size != 0));
        std::lock_guard page_lock(sealed_write_pages_mutex);
        for (auto page = begin; page < end;) {
            const auto [entry, was_inserted] = sealed_write_pages.try_emplace(page,
                SealedWritePage{mapping.jit_backing_object, range.original, gate});
            if (!was_inserted && (entry->second.object_id != mapping.jit_backing_object ||
                                  entry->second.gate != gate)) {
                for (const auto address : inserted) sealed_write_pages.erase(address);
                return false;
            }
            if (was_inserted) inserted.push_back(page);
            if (end - page <= page_size) break;
            page += page_size;
        }
    } catch (const std::bad_alloc&) {
        std::lock_guard page_lock(sealed_write_pages_mutex);
        for (const auto address : inserted) sealed_write_pages.erase(address);
        return false;
    }
    return true;
}

void unregister_sealed_write_page_range(uint64_t object_id,
                                        const SealedProtection& range) noexcept {
    if (!object_id || !range.address || !range.length) return;
    const uintptr_t page_size = system_info().dwPageSize;
    const auto begin = reinterpret_cast<uintptr_t>(range.address);
    if (!page_size || begin > UINTPTR_MAX - range.length) return;
    const auto end = begin + range.length;
    std::lock_guard page_lock(sealed_write_pages_mutex);
    for (auto page = begin; page < end;) {
        const auto entry = sealed_write_pages.find(page);
        if (entry != sealed_write_pages.end() && entry->second.object_id == object_id)
            sealed_write_pages.erase(entry);
        if (end - page <= page_size) break;
        page += page_size;
    }
}

std::mutex dynamic_syscall_handler_mutex;
PVOID dynamic_syscall_handler_registration = nullptr;
std::mutex dynamic_control_flow_handler_mutex;
PVOID dynamic_control_flow_handler_registration = nullptr;

struct DynamicTranslationContext {
    uintptr_t start;
    size_t instruction_length;
    uint64_t object_id;
    uint64_t backing_start;
    uintptr_t shadow_start;
    std::vector<uintptr_t> syscall_sites;
    std::vector<uintptr_t> control_flow_sites;
    std::vector<winand_guest_pc_map_entry> pc_map;
    std::vector<size_t> instruction_entries;
    size_t shadow_capacity;
};
thread_local DynamicTranslationContext* active_translation_context = nullptr;

bool object_range_is_published(uint64_t object_id, uint64_t begin, uint64_t length,
                               uint64_t generation);
bool mapping_backing_range(const Mapping& mapping, uintptr_t start, size_t length,
                           uint64_t& backing_start);

bool dynamic_syscall_trap_is_current(uintptr_t site) {
    // A syscall can execute in an old immutable shadow after its source
    // generation has been invalidated. The execution lease pins that shadow
    // and carries the generation that was validated at entry; dispatch against
    // that lease without taking mapping_mutex, which may be held by an
    // invalidator waiting for this very execution to finish.
    const auto* active = active_guest_code_execution;
    if (!active || !active->entered || active->owner_thread != ::GetCurrentThreadId())
        return false;
    // PC maps are relative to the complete shadow allocation. `shadow_begin`
    // is the entry address for this lease and may point into a later function
    // in the same published allocation.
    const auto shadow_begin = reinterpret_cast<uintptr_t>(active->shadow->address);
    if (site < shadow_begin ||
        site - shadow_begin >= active->shadow->registered_length)
        return false;
    size_t guest_offset = 0;
    if (!map_shadow_offset_to_guest(active->shadow->pc_map,
            static_cast<size_t>(site - shadow_begin), guest_offset) ||
        active->source_backing_offset < active->shadow->source_backing_begin ||
        guest_offset < active->source_backing_offset -
            active->shadow->source_backing_begin ||
        guest_offset - (active->source_backing_offset -
            active->shadow->source_backing_begin) >= active->length ||
        !active->source_object_id ||
        active->shadow->source_backing_begin > UINT64_MAX - guest_offset)
        return false;
    const uint64_t trap_backing_offset =
        active->shadow->source_backing_begin + guest_offset;

    const std::lock_guard trap_lock(dynamic_syscall_traps_mutex);
    const auto trap_it = dynamic_syscall_traps.find(site);
    if (trap_it == dynamic_syscall_traps.end()) return false;
    const auto& trap = trap_it->second;
    return trap.object_id == active->source_object_id &&
        trap.backing_offset == trap_backing_offset &&
        trap.generation == active->source_generation;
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
    cpu.Rax = static_cast<uint64_t>(result);
    cpu.Rip += 2;
    cpu.Rcx = cpu.Rip;
    cpu.R11 = cpu.EFlags;
    return EXCEPTION_CONTINUE_EXECUTION;
}

bool dynamic_control_flow_trap_is_current(
        uintptr_t site, DynamicControlFlowTrap& trap,
        uintptr_t& guest_pc) noexcept {
    const auto* active = active_guest_code_execution;
    if (!active || !active->entered ||
        active->owner_thread != ::GetCurrentThreadId()) return false;
    const auto shadow_begin = reinterpret_cast<uintptr_t>(active->shadow->address);
    if (site < shadow_begin || site - shadow_begin >= active->shadow->registered_length)
        return false;
    size_t guest_offset = 0;
    if (!map_shadow_offset_to_guest(active->shadow->pc_map,
            static_cast<size_t>(site - shadow_begin), guest_offset) ||
        guest_offset >= active->shadow->source_instruction_length ||
        guest_offset >= active->shadow->source_bytes.size() ||
        active->source_backing_offset < active->shadow->source_backing_begin ||
        guest_offset < active->source_backing_offset -
            active->shadow->source_backing_begin ||
        guest_offset - (active->source_backing_offset -
            active->shadow->source_backing_begin) >= active->length ||
        !active->source_object_id ||
        active->shadow->source_backing_begin > UINT64_MAX - guest_offset ||
        active->shadow->source_guest_begin > UINTPTR_MAX - guest_offset)
        return false;

    const auto backing_offset = active->shadow->source_backing_begin + guest_offset;
    const std::lock_guard trap_lock(dynamic_control_flow_traps_mutex);
    const auto found = dynamic_control_flow_traps.find(site);
    if (found == dynamic_control_flow_traps.end() ||
        found->second.object_id != active->source_object_id ||
        found->second.backing_offset != backing_offset ||
        found->second.generation != active->source_generation ||
        found->second.source_offset != guest_offset ||
        found->second.instruction_length == 0 ||
        found->second.instruction_length >
            active->shadow->source_bytes.size() - guest_offset)
        return false;
    trap = found->second;
    guest_pc = active->shadow->source_guest_begin + guest_offset;
    return true;
}

bool trace_unclaimed_control_flow_traps() noexcept {
    static const bool enabled = [] {
        char value[2]{};
        return ::GetEnvironmentVariableA(
            "WINAND_WUGE_TRACE_CONTROL_FLOW", value, 2) == 1 && value[0] == '1';
    }();
    return enabled;
}

void report_unclaimed_control_flow_trap(const char* reason, uintptr_t site,
        const ActiveCodeExecution* active, const DynamicControlFlowTrap* trap,
        uintptr_t guest_pc) noexcept {
    if (!trace_unclaimed_control_flow_traps()) return;
    static std::atomic<uint64_t> reports{0};
    const auto sequence = reports.fetch_add(1, std::memory_order_relaxed);
    if (sequence >= 64) return;
    std::fprintf(stderr,
        "[WinAnd WUGE control-flow] unclaimed seq=%llu reason=%s shadow=%p "
        "guest=%p kind=%u instruction-length=%zu active=%p entered=%u "
        "owner-thread=%lu current-thread=%lu object=%llu generation=%llu "
        "backing-offset=%llx source-offset=%zu\n",
        static_cast<unsigned long long>(sequence), reason,
        reinterpret_cast<void*>(site), reinterpret_cast<void*>(guest_pc),
        trap ? static_cast<unsigned>(trap->kind) : 0u,
        trap ? trap->instruction_length : 0u, static_cast<const void*>(active),
        active && active->entered ? 1u : 0u,
        active ? static_cast<unsigned long>(active->owner_thread) : 0ul,
        static_cast<unsigned long>(::GetCurrentThreadId()),
        static_cast<unsigned long long>(active ? active->source_object_id : 0),
        static_cast<unsigned long long>(active ? active->source_generation : 0),
        static_cast<unsigned long long>(active ? active->source_backing_offset : 0),
        trap ? trap->source_offset : 0);
    std::fflush(stderr);
}

LONG CALLBACK HandleDynamicGuestControlFlow(EXCEPTION_POINTERS* exception) {
    if (!exception || !exception->ExceptionRecord || !exception->ContextRecord ||
        exception->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    auto& cpu = *exception->ContextRecord;
    const auto site = static_cast<uintptr_t>(cpu.Rip);
    DynamicControlFlowTrap trap{};
    uintptr_t guest_pc = 0;
    if (!dynamic_control_flow_trap_is_current(site, trap, guest_pc)) {
        if (trace_unclaimed_control_flow_traps()) {
            const auto* active = active_guest_code_execution;
            bool registered = false;
            {
                const std::lock_guard lock(dynamic_control_flow_traps_mutex);
                registered = dynamic_control_flow_traps.contains(site);
            }
            report_unclaimed_control_flow_trap(
                registered ? "registered-site-not-current" : "site-not-registered",
                site, active, nullptr, 0);
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const auto* active = active_guest_code_execution;
    if (!active) {
        report_unclaimed_control_flow_trap("missing-active-execution", site,
            nullptr, &trap, guest_pc);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const auto dispatcher = active->shadow->image_dispatcher
        ? active->shadow->image_dispatcher
        : guest_control_flow_dispatcher.load(std::memory_order_acquire);
    if (!dispatcher) {
        report_unclaimed_control_flow_trap("missing-dispatcher", site,
            active, &trap, guest_pc);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (dispatcher(guest_pc,
            active->shadow->source_bytes.data() + trap.source_offset,
            trap.instruction_length, trap.kind, &cpu) == 0) {
        report_unclaimed_control_flow_trap("dispatcher-rejected-instruction",
            site, active, &trap, guest_pc);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

bool ensure_dynamic_syscall_handler() {
    const std::lock_guard lock(dynamic_syscall_handler_mutex);
    if (!dynamic_syscall_handler_registration)
        dynamic_syscall_handler_registration =
            AddVectoredExceptionHandler(1, HandleDynamicGuestSyscall);
    return dynamic_syscall_handler_registration != nullptr;
}

bool ensure_dynamic_control_flow_handler() {
    const std::lock_guard lock(dynamic_control_flow_handler_mutex);
    if (!dynamic_control_flow_handler_registration)
        dynamic_control_flow_handler_registration =
            AddVectoredExceptionHandler(1, HandleDynamicGuestControlFlow);
    return dynamic_control_flow_handler_registration != nullptr;
}

void retire_dynamic_syscall_traps(const std::vector<uintptr_t>& sites) {
    if (sites.empty()) return;
    const std::lock_guard lock(dynamic_syscall_traps_mutex);
    for (const uintptr_t site : sites) dynamic_syscall_traps.erase(site);
}

void retire_dynamic_control_flow_traps(const std::vector<uintptr_t>& sites) {
    if (sites.empty()) return;
    const std::lock_guard lock(dynamic_control_flow_traps_mutex);
    for (const auto site : sites) dynamic_control_flow_traps.erase(site);
}

ShadowCode::~ShadowCode() {
    if (address) {
        const std::lock_guard lock(published_unwind_ranges_mutex);
        const auto found = published_unwind_ranges.find(
            reinterpret_cast<uintptr_t>(address));
        if (found != published_unwind_ranges.end()) {
            const auto owner = found->second.lock();
            if (!owner || owner.get() == this) published_unwind_ranges.erase(found);
        }
    }
    retire_dynamic_syscall_traps(syscall_sites);
    retire_dynamic_control_flow_traps(control_flow_sites);
    if (address)
        winand_unregister_guest_shadow_range(address, registered_length);
	if (address) {
		if (decommit_on_release)
			VirtualFree(address, length, MEM_DECOMMIT);
		else
			VirtualFree(address, 0, MEM_RELEASE);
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

void commit_dynamic_control_flow_traps(const DynamicTranslationContext& context,
                                      uint64_t generation) {
    if (context.control_flow_sites.empty()) return;
    const std::lock_guard lock(dynamic_control_flow_traps_mutex);
    for (const auto site : context.control_flow_sites) {
        const auto found = dynamic_control_flow_traps.find(site);
        if (found != dynamic_control_flow_traps.end())
            found->second.generation = generation;
    }
}

bool currently_executable(uintptr_t start, size_t length);
bool currently_immutable_readable(uintptr_t start, size_t length);
int fail(int error);
uint64_t publish_guest_code_locked(Mapping*& mapping,
                                   std::unique_lock<std::mutex>& mapping_lock,
                                   uintptr_t start, size_t length,
                                   size_t instruction_length, bool require_executable,
                                   bool apply_final_protection, DWORD final_protection);

// WUGE: process-wide monotonic source for executable generations. Every
// publish/unpublish takes the next value, so a stale translation can never
// accidentally match a later generation of the same or an unrelated range.
std::atomic<uint64_t> next_exec_generation{1};
std::atomic<uint64_t> next_guest_memory_object{1};

void assign_guest_memory_identity(Mapping& mapping) {
    // Shared special-section descriptor aliases and shared views of the same
    // Windows file object share a WinAnd-owned identity. MAP_PRIVATE views and
    // anonymous mappings receive independent identities.
    if (mapping.region.shared && mapping.region.shared_object_id) {
        for (const auto& [base, existing] : mappings) {
            (void)base;
            if (existing.region.shared && existing.region.shared_object_id ==
                    mapping.region.shared_object_id) {
                mapping.jit_backing_object = existing.jit_backing_object;
                break;
            }
        }
        if (!mapping.jit_backing_object)
            mapping.jit_backing_object =
                next_guest_memory_object.fetch_add(1, std::memory_order_relaxed);
    } else if (mapping.region.shared && (mapping.region.device || mapping.region.inode)) {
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

DWORD page_protection(int protection, bool copy);

bool guest_protection_at(const Mapping& mapping, size_t offset, int& protection) {
    const auto found = std::upper_bound(mapping.guest_protections.begin(),
        mapping.guest_protections.end(), offset,
        [](size_t address, const GuestProtectionRange& range) {
            return address < range.begin;
        });
    if (found == mapping.guest_protections.begin()) return false;
    const auto& range = *std::prev(found);
    if (offset >= range.end) return false;
    protection = range.protection;
    return true;
}

bool guest_range_has_execute(const Mapping& mapping, uintptr_t start, size_t length) {
    if (!length || start < mapping.region.start ||
        start - mapping.region.start > mapping.length ||
        length > mapping.length - (start - mapping.region.start))
        return false;
    const size_t begin = static_cast<size_t>(start - mapping.region.start);
    const size_t end = begin + length;
    return std::any_of(mapping.guest_protections.begin(),
        mapping.guest_protections.end(), [begin, end](const GuestProtectionRange& range) {
            return range.begin < end && begin < range.end &&
                (range.protection & PROT_EXEC) != 0;
        });
}

bool guest_range_is_publishable(const Mapping& mapping, uintptr_t start, size_t length) {
    if (!length || start < mapping.region.start ||
        start - mapping.region.start > mapping.length ||
        length > mapping.length - (start - mapping.region.start))
        return false;
    const size_t begin = static_cast<size_t>(start - mapping.region.start);
    const size_t end = begin + length;
    size_t covered = begin;
    for (const auto& range : mapping.guest_protections) {
        if (range.end <= covered) continue;
        if (range.begin > covered || !(range.protection & PROT_EXEC) ||
            (range.protection & PROT_WRITE))
            return false;
        covered = (std::min)(end, range.end);
        if (covered == end) return true;
    }
    return false;
}

bool replace_guest_protection(const Mapping& mapping, uintptr_t start, size_t length,
                              int protection,
                              std::vector<GuestProtectionRange>& updated) {
    if (!length || start < mapping.region.start ||
        start - mapping.region.start > mapping.length ||
        length > mapping.length - (start - mapping.region.start))
        return false;
    const size_t begin = static_cast<size_t>(start - mapping.region.start);
    const size_t end = begin + length;
    try {
        updated.clear();
        updated.reserve(mapping.guest_protections.size() + 2);
        for (const auto& range : mapping.guest_protections) {
            if (range.end <= begin || range.begin >= end) {
                updated.push_back(range);
                continue;
            }
            if (range.begin < begin)
                updated.push_back({range.begin, begin, range.protection});
            if (range.end > end)
                updated.push_back({end, range.end, range.protection});
        }
        updated.push_back({begin, end, protection});
        std::sort(updated.begin(), updated.end(),
            [](const GuestProtectionRange& left, const GuestProtectionRange& right) {
                return left.begin < right.begin;
            });
        std::vector<GuestProtectionRange> merged;
        merged.reserve(updated.size());
        for (const auto& range : updated) {
            if (!merged.empty() && merged.back().end == range.begin &&
                merged.back().protection == range.protection) {
                merged.back().end = range.end;
            } else {
                merged.push_back(range);
            }
        }
        updated = std::move(merged);
    } catch (const std::bad_alloc&) {
        updated.clear();
        return false;
    }
    return true;
}

bool truncate_guest_protections(std::vector<GuestProtectionRange>& ranges,
                                size_t old_length, size_t new_length,
                                size_t removed_prefix = 0) {
    if (removed_prefix > old_length || new_length > old_length - removed_prefix)
        return false;
    const size_t kept_end = removed_prefix + new_length;
    for (auto it = ranges.begin(); it != ranges.end();) {
        const auto overlap_begin = (std::max)(it->begin, removed_prefix);
        const auto overlap_end = (std::min)(it->end, kept_end);
        if (overlap_begin >= overlap_end) {
            it = ranges.erase(it);
        } else {
            it->begin = overlap_begin - removed_prefix;
            it->end = overlap_end - removed_prefix;
            ++it;
        }
    }
    return true;
}

bool extend_guest_protections(const Mapping& mapping, size_t new_length,
                              std::vector<GuestProtectionRange>& extended) {
    if (new_length < mapping.length || mapping.guest_protections.empty()) return false;
    try {
        extended = mapping.guest_protections;
        if (new_length == mapping.length) return true;
        const auto last_protection = mapping.guest_protections.back().protection;
        if (extended.back().end != mapping.length) return false;
        if (extended.back().protection == last_protection) {
            extended.back().end = new_length;
        } else {
            extended.push_back({mapping.length, new_length, last_protection});
        }
    } catch (const std::bad_alloc&) {
        extended.clear();
        return false;
    }
    return true;
}

DWORD readonly_protection(DWORD protection) {
    DWORD result = protection & ~DWORD{0xff};
    switch (protection & 0xff) {
        case PAGE_READWRITE:
        case PAGE_WRITECOPY:
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY:
        case PAGE_EXECUTE_READ:
            return result | PAGE_READONLY;
        case PAGE_EXECUTE:
            return result | PAGE_NOACCESS;
        default:
            return protection;
    }
}

bool restore_sealed_write_range(Mapping& mapping, const SealedProtection& sealed) {
    const auto sealed_begin = reinterpret_cast<uintptr_t>(sealed.address);
    if (sealed.length > UINTPTR_MAX - sealed_begin) return false;
    const auto sealed_end = sealed_begin + sealed.length;
    auto cursor = sealed_begin;
    while (cursor < sealed_end) {
        const auto offset = static_cast<size_t>(cursor - mapping.region.start);
        int guest_protection = PROT_NONE;
        if (!guest_protection_at(mapping, offset, guest_protection)) return false;
        size_t segment_end = mapping.length;
        for (const auto& range : mapping.guest_protections) {
            if (range.begin <= offset && offset < range.end) {
                segment_end = range.end;
                break;
            }
        }
        const auto next = (std::min)(sealed_end,
            mapping.region.start + segment_end);
        DWORD ignored = 0;
        if (next <= cursor || !VirtualProtect(reinterpret_cast<void*>(cursor),
                next - cursor, page_protection(guest_protection, mapping.copy), &ignored))
            return false;
        cursor = next;
    }
    return true;
}

const SYSTEM_INFO& system_info();

bool open_sealed_write_page_for_pending_invalidation(const void* address) {
    if (!address) return false;
    const uintptr_t page_size = system_info().dwPageSize;
    if (!page_size || (page_size & (page_size - 1))) return false;
    const auto fault_address = reinterpret_cast<uintptr_t>(address);
    const auto page = fault_address & ~(page_size - 1);

    SealedWritePage sealed{};
    {
        std::lock_guard page_lock(sealed_write_pages_mutex);
        const auto found = sealed_write_pages.find(page);
        if (found == sealed_write_pages.end()) return false;
        sealed = found->second;
    }
    const auto* active = active_guest_code_execution;
    if (!sealed.object_id || !sealed.gate || !active || !active->entered ||
        active->source_object_id != sealed.object_id || active->gate != sealed.gate ||
        !sealed.gate->is_closed())
        return false;

    sealed.gate->mark_pending_write_fault();
    MEMORY_BASIC_INFORMATION info{};
    if (::VirtualQuery(address, &info, sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT || protection_is_writable(info.Protect))
        return false;
    DWORD ignored = 0;
    return ::VirtualProtect(reinterpret_cast<void*>(page), page_size,
        sealed.writable_protection, &ignored) != FALSE;
}

LONG CALLBACK handle_sealed_guest_write_fault(EXCEPTION_POINTERS* exception) {
    if (!exception || !exception->ExceptionRecord ||
        exception->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
        exception->ExceptionRecord->NumberParameters < 2 ||
        exception->ExceptionRecord->ExceptionInformation[0] != 1)
        return EXCEPTION_CONTINUE_SEARCH;
    try {
        const auto* address = reinterpret_cast<const void*>(
            exception->ExceptionRecord->ExceptionInformation[1]);
        return open_sealed_write_page_for_pending_invalidation(address) ||
               winand_guest_jit_handle_write_fault(address)
            ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
    } catch (...) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
}

bool ensure_sealed_write_fault_handler() {
    struct Registration {
        PVOID handle = ::AddVectoredExceptionHandler(1, handle_sealed_guest_write_fault);
        ~Registration() {
            if (handle) ::RemoveVectoredExceptionHandler(handle);
        }
    };
    static Registration registration;
    return registration.handle != nullptr;
}

bool seal_object_writable_aliases(uint64_t object_id, uint64_t backing_start,
                                  size_t backing_length) {
    if (!ensure_sealed_write_fault_handler() || !object_id || !backing_length ||
        backing_length > (std::numeric_limits<uint64_t>::max)() - backing_start)
        return false;
    const uint64_t backing_end = backing_start + backing_length;
    const uint64_t page_size = system_info().dwPageSize;
    std::vector<std::pair<Mapping*, size_t>> prior_seal_counts;
    try {
        prior_seal_counts.reserve(mappings.size());
        for (auto& [base, mapping] : mappings) {
            (void)base;
            if (mapping.jit_backing_object == object_id)
                prior_seal_counts.emplace_back(&mapping, mapping.sealed_write_ranges.size());
        }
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
            // VirtualProtect applies to complete pages. Conservatively track
            // and seal every page touched by the published bytes, including
            // boundary pages that also contain unrelated guest data.
            if (raw_end > (std::numeric_limits<uintptr_t>::max)() -
                    static_cast<uintptr_t>(page_size - 1))
                goto rollback;
            const auto page_mask = static_cast<uintptr_t>(page_size - 1);
            const auto start = raw_start &
                ~page_mask;
            const auto end = std::min(mapping_start + mapping.length,
                (raw_end + page_mask) & ~page_mask);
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
                    // Keep one retirement record per host page. A single
                    // VirtualQuery region can span many pages, but retaining
                    // published bytes on a later page must not keep an
                    // invalidated earlier page sealed.
                    for (auto page_cursor = cursor; page_cursor < segment_end;) {
                        const auto remaining = segment_end - page_cursor;
                        const auto page_end = remaining <= page_size
                            ? segment_end
                            : page_cursor + static_cast<uintptr_t>(page_size);
                        const SealedProtection sealed_page{
                            reinterpret_cast<void*>(page_cursor),
                            static_cast<size_t>(page_end - page_cursor), info.Protect};
                        mapping.sealed_write_ranges.push_back(sealed_page);
                        DWORD ignored = 0;
                        if (!VirtualProtect(reinterpret_cast<void*>(page_cursor),
                                sealed_page.length, readonly_protection(info.Protect), &ignored))
                            goto rollback;
                        if (!register_sealed_write_page_range(mapping, sealed_page))
                            goto rollback;
                        page_cursor = page_end;
                    }
                }
                cursor = segment_end;
            }
        }
        return true;
    } catch (const std::bad_alloc&) {
    }

rollback:
    for (const auto& [mapping, prior_count] : prior_seal_counts) {
        while (mapping->sealed_write_ranges.size() > prior_count) {
            const auto& sealed = mapping->sealed_write_ranges.back();
            if (!restore_sealed_write_range(*mapping, sealed))
                break;
            unregister_sealed_write_page_range(mapping->jit_backing_object, sealed);
            mapping->sealed_write_ranges.pop_back();
        }
    }
    return false;
}

bool restore_object_writable_aliases(uint64_t object_id) {
    const auto published = published_code_ranges.find(object_id);
    bool restored = true;
    for (auto& [base, mapping] : mappings) {
        (void)base;
        if (mapping.jit_backing_object != object_id) continue;
        for (auto it = mapping.sealed_write_ranges.begin();
             it != mapping.sealed_write_ranges.end();) {
            const auto address = reinterpret_cast<uintptr_t>(it->address);
            if (address < mapping.region.start || address - mapping.region.start > mapping.length ||
                it->length > mapping.length - (address - mapping.region.start)) {
                restored = false;
                ++it;
                continue;
            }
            const uint64_t displacement = static_cast<uint64_t>(address - mapping.region.start);
            if (mapping.jit_backing_offset > UINT64_MAX - displacement) {
                restored = false;
                ++it;
                continue;
            }
            const uint64_t begin = mapping.jit_backing_offset + displacement;
            if (it->length > UINT64_MAX - begin) {
                restored = false;
                ++it;
                continue;
            }
            const uint64_t end = begin + it->length;
            bool retains_published_bytes = false;
            if (published != published_code_ranges.end()) {
                const auto next = published->second.lower_bound(begin);
                retains_published_bytes =
                    (next != published->second.end() && next->second.begin < end) ||
                    (next != published->second.begin() &&
                        std::prev(next)->second.end > begin);
            }
            if (retains_published_bytes) {
                ++it;
                continue;
            }
            if (restore_sealed_write_range(mapping, *it)) {
                unregister_sealed_write_page_range(mapping.jit_backing_object, *it);
                it = mapping.sealed_write_ranges.erase(it);
            } else {
                restored = false;
                ++it;
            }
        }
    }
    return restored;
}

bool object_range_overlaps_published(uint64_t object_id, uint64_t begin,
                                     uint64_t length) {
    if (!object_id || !length || length > UINT64_MAX - begin) return false;
    const auto found = published_code_ranges.find(object_id);
    if (found == published_code_ranges.end()) return false;
    const uint64_t end = begin + length;
    const auto next = found->second.lower_bound(begin);
    if (next != found->second.end() && next->second.begin < end) return true;
    return next != found->second.begin() && std::prev(next)->second.end > begin;
}

bool object_range_is_published(uint64_t object_id, uint64_t begin, uint64_t length,
                               uint64_t generation) {
    if (!object_id || !length || length > (std::numeric_limits<uint64_t>::max)() - begin)
        return false;
    const auto ranges = published_code_ranges.find(object_id);
    if (ranges == published_code_ranges.end()) return false;
    const uint64_t end = begin + length;
    const auto after = ranges->second.upper_bound(begin);
    if (after == ranges->second.begin()) return false;
    const auto& range = std::prev(after)->second;
    return (!generation || range.generation == generation) &&
        begin >= range.begin && end <= range.end;
}

bool object_range_is_fully_published(uint64_t object_id, uint64_t begin, uint64_t length) {
    if (!object_id || !length || length > (std::numeric_limits<uint64_t>::max)() - begin)
        return false;
    const auto ranges = published_code_ranges.find(object_id);
    if (ranges == published_code_ranges.end()) return false;

    const uint64_t end = begin + length;
    auto range = ranges->second.upper_bound(begin);
    if (range != ranges->second.begin()) --range;
    uint64_t covered_until = begin;
    for (; range != ranges->second.end() && covered_until < end; ++range) {
        const auto& current = range->second;
        if (current.end <= covered_until) continue;
        if (current.begin > covered_until) return false;
        covered_until = (std::min)(end, current.end);
    }
    return covered_until == end;
}

uint64_t object_range_generation(uint64_t object_id, uint64_t begin, uint64_t length) {
    if (!object_id || !length || length > (std::numeric_limits<uint64_t>::max)() - begin)
        return 0;
    const auto ranges = published_code_ranges.find(object_id);
    if (ranges == published_code_ranges.end()) return 0;
    const auto after = ranges->second.upper_bound(begin);
    if (after == ranges->second.begin()) return 0;
    const auto& range = std::prev(after)->second;
    return begin + length <= range.end ? range.generation : 0;
}

uint64_t object_range_generation_with_translated_prefix(
    uint64_t object_id, uint64_t begin, uint64_t length, uint64_t instruction_length) {
    if (!instruction_length || instruction_length > length ||
        length > (std::numeric_limits<uint64_t>::max)() - begin)
        return 0;
    const auto ranges = published_code_ranges.find(object_id);
    if (ranges == published_code_ranges.end()) return 0;
    const auto after = ranges->second.upper_bound(begin);
    if (after == ranges->second.begin()) return 0;
    const auto& range = std::prev(after)->second;
    const uint64_t end = begin + length;
    const uint64_t instruction_end = begin + instruction_length;
    return end <= range.end && begin >= range.translated_begin &&
        instruction_end <= range.translated_end ? range.generation : 0;
}

bool published_ranges_overlap(const PublishedCodeRanges& ranges,
                              uint64_t begin, uint64_t end) {
    if (begin >= end) return false;
    const auto next = ranges.lower_bound(begin);
    if (next != ranges.end() && next->second.begin < end) return true;
    return next != ranges.begin() && std::prev(next)->second.end > begin;
}

bool insert_published_code_range(PublishedCodeRanges& ranges,
                                 PublishedCodeRange value) {
    auto position = ranges.lower_bound(value.begin);
    if ((position != ranges.begin() && std::prev(position)->second.end > value.begin) ||
        (position != ranges.end() && position->second.begin < value.end))
        return false;
    auto [current, inserted] = ranges.emplace(value.begin, std::move(value));
    if (!inserted) return false;
    // Adjacent ranges may merge only when they share the same shadow owner.
    if (current != ranges.begin()) {
        auto previous = std::prev(current);
        auto& before = previous->second;
        auto& item = current->second;
        if (before.end == item.begin && before.generation == item.generation &&
            before.shadow == item.shadow && before.translated_end >= item.translated_begin) {
            before.end = item.end;
            before.translated_begin = std::min(before.translated_begin, item.translated_begin);
            before.translated_end = std::max(before.translated_end, item.translated_end);
            ranges.erase(current);
            current = previous;
        }
    }
    const auto next = std::next(current);
    if (next != ranges.end()) {
        auto& item = current->second;
        const auto& after = next->second;
        if (item.end == after.begin && item.generation == after.generation &&
            item.shadow == after.shadow && item.translated_end >= after.translated_begin) {
            item.end = after.end;
            item.translated_begin = std::min(item.translated_begin, after.translated_begin);
            item.translated_end = std::max(item.translated_end, after.translated_end);
            ranges.erase(next);
        }
    }
    return true;
}

void erase_published_code_ranges_for_shadow(PublishedCodeRanges& ranges,
                                             const std::shared_ptr<ShadowCode>& shadow) {
    for (auto range = ranges.begin(); range != ranges.end();) {
        if (range->second.shadow == shadow) range = ranges.erase(range);
        else ++range;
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
                                             uint64_t invalidated_length,
                                             std::unique_lock<std::mutex>& mapping_lock,
                                             bool wait_for_executions = true) {
    if (!mapping_lock.owns_lock() || mapping_lock.mutex() != &mapping_mutex ||
        !object_id || invalidated_length >
        (std::numeric_limits<uint64_t>::max)() - invalidated_begin)
        return fail(22), 0;

    auto execution_gate = execution_gate_locked(object_id);
    if (!execution_gate) return fail(12), 0;

    std::unique_lock<std::mutex> retirement_lock;
    if (wait_for_executions) {
        // Do not hold the mapping registry while waiting for active guest
        // frames. Their registered CALL traps need that registry to acquire
        // same-generation nested leases and finish the current execution.
        mapping_lock.unlock();
        retirement_lock = std::unique_lock<std::mutex>(
            execution_gate->retirement_mutex());
        mapping_lock.lock();
        if (execution_gate_locked(object_id) != execution_gate)
            return fail(11), 0;
    } else if (execution_gate->is_closed()) {
        // A blocking retirement owns the closed gate and will observe this
        // pending mutation after its active leases drain. The caller can then
        // safely modify source bytes while new generation entries are barred.
        execution_gate->mark_pending_write_fault();
        return execution_gate->current_generation();
    }

    CodeExecutionGatePause execution_pause(execution_gate, false);
    if (!execution_pause.acquired()) return fail(16), 0;

    if (wait_for_executions) {
        mapping_lock.unlock();
        execution_gate->wait_for_executions();
        mapping_lock.lock();
    }

    // A leased guest may write through a sealed alias while an invalidator
    // waits with the mapping lock released. The write-fault path marks this
    // gate pending; once leases drain, retire the whole backing object before
    // reopening admission.
    const bool pending_write_fault = execution_gate->has_pending_write_fault();
    if (pending_write_fault) {
        uint64_t object_begin = (std::numeric_limits<uint64_t>::max)();
        uint64_t object_end = 0;
        for (const auto& [base, mapping] : mappings) {
            (void)base;
            if (mapping.jit_backing_object != object_id) continue;
            if (mapping.jit_backing_offset > UINT64_MAX - mapping.length)
                return fail(75), 0;
            object_begin = (std::min)(object_begin, mapping.jit_backing_offset);
            object_end = (std::max)(object_end,
                mapping.jit_backing_offset + mapping.length);
        }
        if (object_begin >= object_end) return fail(22), 0;
        invalidated_begin = object_begin;
        invalidated_length = object_end - object_begin;
    }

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
            auto first = ranges.lower_bound(invalidated_begin);
            if (first != ranges.begin() && std::prev(first)->second.end > invalidated_begin)
                --first;
            if (first != ranges.end() && first->second.begin < invalidated_end) {
                PublishedCodeRanges updated_ranges;
                for (const auto& [_, range] : ranges) {
                    if (invalidated_end <= range.begin || range.end <= invalidated_begin) {
                        updated_ranges.emplace(range.begin, range);
                        continue;
                    }
                    if (range.begin < invalidated_begin) {
                        PublishedCodeRange left{range.begin, invalidated_begin,
                            range.generation, std::min(range.translated_begin, invalidated_begin),
                            std::min(range.translated_end, invalidated_begin), range.shadow};
                        updated_ranges.emplace(left.begin, std::move(left));
                    }
                    if (invalidated_end < range.end) {
                        PublishedCodeRange right{invalidated_end, range.end,
                            range.generation, std::max(range.translated_begin, invalidated_end),
                            std::max(range.translated_end, invalidated_end), range.shadow};
                        updated_ranges.emplace(right.begin, std::move(right));
                    }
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

    if (pending_write_fault && !restore_object_writable_aliases(object_id))
        return fail(13), 0;
    execution_gate->clear_pending_write_fault();
    execution_gate->advance_generation();

    return generation;
}

// Retire the exact backing interval being removed from a mapping. Retirement
// may release mapping_mutex while active guest leases drain, so the map entry
// must be looked up again before the caller continues to mutate it.
uint64_t retire_mapping_code_range(
        std::map<uintptr_t, Mapping>::iterator& entry,
        uintptr_t mapping_key, uintptr_t address, size_t length,
        std::unique_lock<std::mutex>& mapping_lock) {
    if (entry == mappings.end() || !length) return fail(22), 0;
    const auto expected_base = entry->second.base;
    const auto expected_length = entry->second.length;
    const auto expected_region_start = entry->second.region.start;
    const auto object_id = entry->second.jit_backing_object;
    const auto expected_backing_offset = entry->second.jit_backing_offset;
    if (!object_id) return 1;

    uint64_t backing_begin = 0;
    if (!mapping_backing_range(entry->second, address, length, backing_begin))
        return fail(75), 0;
    const auto generation = advance_object_generation_for_range(
        object_id, backing_begin, length, mapping_lock);
    if (!generation) return 0;

    entry = mappings.find(mapping_key);
    if (entry == mappings.end() || entry->second.base != expected_base ||
        entry->second.length != expected_length ||
        entry->second.region.start != expected_region_start ||
        entry->second.jit_backing_object != object_id ||
        entry->second.jit_backing_offset != expected_backing_offset)
        return fail(11), 0;
    if (!restore_object_writable_aliases(object_id)) return fail(13), 0;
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
    (void)new_mapping;
    (void)executable_start;
    (void)executable_length;
    // Syscall traps belong to immutable shadow addresses. Guest aliases share
    // one shadow generation and therefore need no alias-specific trap entries.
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
    // Guest executable mappings are source storage only. Guest instructions
    // execute from immutable WUGE shadows, never from their original mapping.
    // Execute-only guest pages cannot be translated because their source bytes
    // are unreadable to the publication coordinator.
    if (protection & PROT_EXEC) {
        if (protection & PROT_WRITE) return copy ? PAGE_WRITECOPY : PAGE_READWRITE;
        return protection & PROT_READ ? PAGE_READONLY : PAGE_NOACCESS;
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
    for (const auto& [base, image] : loaded_images) {
        (void)base;
        for (const auto& region : image.regions) {
            if (!region.path.empty()) regions.push_back(region);
        }
    }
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
    if (!base || !path || (count && !segments)) return -1;
    try {
        StaticGuestImage image{};
        image.base = reinterpret_cast<uintptr_t>(base);
        image.object_id = next_guest_memory_object.fetch_add(1, std::memory_order_relaxed);
        image.generation = next_exec_generation.fetch_add(1, std::memory_order_relaxed);
        image.regions.reserve(count);
        for (size_t index = 0; index < count; ++index) {
            const auto& segment = segments[index];
            if (segment.start >= segment.end) return -1;
            image.regions.push_back({segment.start, segment.end, segment.offset,
                0, 0, false, path});
        }
        std::lock_guard lock(mapping_mutex);
        const bool inserted = loaded_images.try_emplace(base, std::move(image)).second;
        return inserted ? 0 : -1;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

int winand_register_guest_image_code_ranges(const void* image_base,
        const winand_guest_image_code_range* ranges, size_t count) {
    if (!image_base || (count && !ranges) || count > 1'000'000) return -1;
    if (!count) return 0;
    const auto base = reinterpret_cast<uintptr_t>(image_base);
    if (!base) return -1;
    try {
        std::map<uintptr_t, StaticImageCodeRange> staged;
        for (size_t index = 0; index < count; ++index) {
            const auto begin = reinterpret_cast<uintptr_t>(ranges[index].guest_entry);
            const auto code_size = ranges[index].code_size;
            if (!begin || !code_size || begin < base ||
                code_size > UINTPTR_MAX - begin)
                return -1;
            if (!currently_immutable_readable(begin, code_size))
                return -1;
            StaticImageCodeRange code_range{};
            code_range.begin = begin;
            code_range.end = begin + code_size;
            code_range.backing_begin = static_cast<uint64_t>(begin - base);
            code_range.source_bytes.resize(code_size);
            std::memcpy(code_range.source_bytes.data(), ranges[index].guest_entry,
                code_size);
            const auto [found, inserted] = staged.emplace(begin,
                std::move(code_range));
            if (!inserted) {
                const auto& duplicate = found->second;
                if (duplicate.end != begin + code_size ||
                    duplicate.source_bytes.size() != code_size ||
                    std::memcmp(duplicate.source_bytes.data(),
                        ranges[index].guest_entry, code_size) != 0)
                    return -1;
            }
        }

        std::lock_guard lock(mapping_mutex);
        const auto image = loaded_images.find(image_base);
        if (image == loaded_images.end()) {
            std::fprintf(stderr,
                "[WinAnd WUGE] static code registration has no image %p\n",
                image_base);
            return -1;
        }

        std::vector<uintptr_t> idempotent;
        idempotent.reserve(staged.size());
        uintptr_t previous_end = 0;
        bool first = true;
        for (const auto& [begin, range] : staged) {
            if (!first && begin < previous_end) return -1;
            previous_end = range.end;
            first = false;
            const auto segment = std::ranges::find_if(image->second.regions,
                [&](const auto& region) {
                    return begin >= region.start && begin < region.end &&
                        range.end - begin <= region.end - begin;
                });
            if (segment == image->second.regions.end() ||
                !currently_immutable_readable(begin, range.end - begin)) {
                std::fprintf(stderr,
                    "[WinAnd WUGE] static code range %p+%zu is outside immutable image memory\n",
                    reinterpret_cast<const void*>(begin),
                    static_cast<size_t>(range.end - begin));
                return -1;
            }
            const auto next = image->second.code_ranges.lower_bound(begin);
            if (next != image->second.code_ranges.end() && next->first == begin) {
                const auto& duplicate = next->second;
                if (duplicate.end != range.end ||
                    duplicate.source_bytes != range.source_bytes)
                    return -1;
                idempotent.push_back(begin);
                continue;
            }
            if (next != image->second.code_ranges.end() && next->first < range.end)
                return -1;
            if (next != image->second.code_ranges.begin() &&
                std::prev(next)->second.end > begin)
                return -1;
            if (static_guest_code_ranges.contains(begin)) return -1;
        }
        for (const auto address : idempotent) staged.erase(address);

        std::map<uintptr_t, StaticGuestCodeRangeRef> staged_refs;
        for (auto& [begin, range] : staged) {
            if (static_guest_code_ranges.contains(begin) ||
                !staged_refs.emplace(begin,
                    StaticGuestCodeRangeRef{image_base, &range}).second)
                return -1;
        }
        image->second.code_ranges.merge(staged);
        static_guest_code_ranges.merge(staged_refs);
        if (!staged.empty() || !staged_refs.empty()) return -1;
        return 0;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

int winand_register_guest_image_code_range(const void* image_base,
        const void* guest_entry, size_t code_size) {
    const winand_guest_image_code_range range{guest_entry, code_size};
    return winand_register_guest_image_code_ranges(image_base, &range, 1);
}

void winand_unregister_image(const void* base) {
    std::unique_lock lock(mapping_mutex);
    auto image = loaded_images.find(base);
    if (image == loaded_images.end()) return;
    const auto gate = execution_gate_locked(image->second.object_id);
    if (gate) {
        lock.unlock();
        std::unique_lock retirement_lock(gate->retirement_mutex());
        lock.lock();
        image = loaded_images.find(base);
        if (image == loaded_images.end() ||
            execution_gate_locked(image->second.object_id) != gate)
            return;
        CodeExecutionGatePause pause(gate, false);
        if (!pause.acquired()) return;
        lock.unlock();
        gate->wait_for_executions();
        lock.lock();
        published_code_ranges.erase(image->second.object_id);
        code_execution_gates.erase(image->second.object_id);
    }
    for (const auto& [begin, _] : image->second.code_ranges)
        static_guest_code_ranges.erase(begin);
    loaded_images.erase(image);
}

static int register_image_unwind_programs(const void* image_base,
        const winand_guest_unwind_program* programs, size_t count,
        const std::shared_ptr<const void>& mapping_owner) {
    const bool mapped = static_cast<bool>(mapping_owner);
    if (!image_base || (count && !programs) || count > 65536)
        return -1;
    try {
        size_t total_instruction_bytes = 0;
        std::vector<StaticUnwindProgram> staged;
        staged.reserve(count);
        // A large majority of FDEs in one ELF share a small number of CIE
        // instruction programs. Intern those immutable byte sequences once
        // per image instead of allocating and copying the same CIE for every
        // function record.
        std::unordered_map<std::uint64_t,
            std::vector<std::shared_ptr<const std::vector<char>>>> cie_cache;
        std::vector<char> fde_storage;
        if (!mapped) {
            cie_cache.reserve((std::min)(count, size_t{64}));
            size_t total_fde_bytes = 0;
            for (size_t index = 0; index < count; ++index) {
                const auto size = programs[index].fde_instruction_size;
                if (size > 64 * 1024 * 1024 - total_fde_bytes) return -1;
                total_fde_bytes += size;
            }
            fde_storage.reserve(total_fde_bytes);
        }

        for (size_t index = 0; index < count; ++index) {
            const auto& source = programs[index];
            if (!source.function_begin || source.function_begin >= source.function_end ||
                !source.code_alignment ||
                (source.cie_instruction_size && !source.cie_instructions) ||
                (source.fde_instruction_size && !source.fde_instructions) ||
                source.function_end > UINTPTR_MAX ||
                source.cie_instruction_size > 1024 * 1024 ||
                source.fde_instruction_size > 1024 * 1024 ||
                source.cie_instruction_size > 64 * 1024 * 1024 - total_instruction_bytes ||
                source.fde_instruction_size > 64 * 1024 * 1024 -
                    total_instruction_bytes - source.cie_instruction_size ||
                source.has_personality_augmentation > 1 ||
                source.has_lsda_encoding > 1 || source.has_fde_augmentation > 1 ||
                source.has_signal_frame > 1 || source.has_legacy_eh_augmentation > 1)
                return -1;

            StaticUnwindProgram program{};
            program.begin = static_cast<uintptr_t>(source.function_begin);
            program.end = static_cast<uintptr_t>(source.function_end);
            program.code_alignment = source.code_alignment;
            program.data_alignment = source.data_alignment;
            program.return_register = source.return_register;
            if (mapped) {
                program.cie_bytes = {static_cast<const char*>(source.cie_instructions),
                    source.cie_instruction_size};
                program.mapped_fde = {static_cast<const char*>(source.fde_instructions),
                    source.fde_instruction_size};
            } else if (source.cie_instruction_size) {
                const auto* const cie_bytes = static_cast<const char*>(source.cie_instructions);
                std::uint64_t hash = 1469598103934665603ull;
                for (size_t byte = 0; byte < source.cie_instruction_size; ++byte) {
                    hash ^= static_cast<unsigned char>(cie_bytes[byte]);
                    hash *= 1099511628211ull;
                }
                hash ^= source.cie_instruction_size;
                hash *= 1099511628211ull;
                auto& candidates = cie_cache[hash];
                for (const auto& candidate : candidates) {
                    if (candidate->size() == source.cie_instruction_size &&
                        std::memcmp(candidate->data(), cie_bytes,
                            source.cie_instruction_size) == 0) {
                        program.cie_instructions = candidate;
                        break;
                    }
                }
                if (!program.cie_instructions) {
                    auto cie = std::make_shared<std::vector<char>>(
                        cie_bytes, cie_bytes + source.cie_instruction_size);
                    program.cie_instructions = cie;
                    candidates.push_back(std::move(cie));
                }
                program.cie_bytes = *program.cie_instructions;
            }
            program.fde_instruction_offset = fde_storage.size();
            program.fde_instruction_size = source.fde_instruction_size;
            if (!mapped && source.fde_instruction_size) {
                const auto* const fde_bytes =
                    static_cast<const char*>(source.fde_instructions);
                fde_storage.insert(fde_storage.end(), fde_bytes,
                    fde_bytes + source.fde_instruction_size);
            }
            total_instruction_bytes += source.cie_instruction_size +
                source.fde_instruction_size;
            program.has_personality_augmentation = source.has_personality_augmentation != 0;
            program.has_lsda_encoding = source.has_lsda_encoding != 0;
            program.has_fde_augmentation = source.has_fde_augmentation != 0;
            program.has_signal_frame = source.has_signal_frame != 0;
            program.has_legacy_eh_augmentation = source.has_legacy_eh_augmentation != 0;
            staged.push_back(std::move(program));
        }

        if (!std::ranges::is_sorted(staged, {}, &StaticUnwindProgram::begin))
            std::ranges::sort(staged, {}, &StaticUnwindProgram::begin);
        uintptr_t previous_end = 0;
        bool first_program = true;
        for (const auto& program : staged) {
            if (!first_program && program.begin < previous_end) return -1;
            previous_end = program.end;
            first_program = false;
        }

        std::lock_guard lock(mapping_mutex);
        const auto image = loaded_images.find(image_base);
        if (image == loaded_images.end()) return -1;
        for (const auto& program : staged) {
            if (program.end <= program.begin ||
                !std::ranges::any_of(image->second.regions,
                    [&](const auto& region) {
                        return program.begin >= region.start &&
                            program.end <= region.end;
                    })) return -1;
        }
        // Publish the immutable backing store and its offset-based index as
        // one transaction under mapping_mutex. Readers never observe a table
        // whose FDE storage has not been installed.
        image->second.unwind_fde_storage = mapped ? nullptr :
            std::make_shared<const std::vector<char>>(std::move(fde_storage));
        image->second.unwind_programs = std::move(staged);
        image->second.unwind_mapping_owner = mapping_owner;
        return 0;
    } catch (...) {
        return -1;
    }
}

extern "C" BIONIC_API int winand_register_image_unwind_programs(
        const void* image_base, const winand_guest_unwind_program* programs,
        size_t count) {
    return register_image_unwind_programs(image_base, programs, count, {});
}

BIONIC_API int bionic::register_mapped_image_unwind_programs(
        const void* image_base, const winand_guest_unwind_program* programs,
        size_t count, const std::shared_ptr<const void>& mapping_owner) {
    if (!mapping_owner) return -1;
    return register_image_unwind_programs(image_base, programs, count, mapping_owner);
}

extern "C" BIONIC_API int winand_guest_jit_copy_static_unwind_program(
    const void* guest_entry, winand_guest_unwind_program_info* info,
    void* cie_buffer, size_t cie_capacity, void* fde_buffer,
    size_t fde_capacity) {
    if (!guest_entry || !info || (cie_capacity && !cie_buffer) ||
        (fde_capacity && !fde_buffer)) return -1;
    *info = {};
    const auto address = reinterpret_cast<uintptr_t>(guest_entry);
    std::lock_guard lock(mapping_mutex);
    for (const auto& [_, image] : loaded_images) {
        auto found = std::upper_bound(image.unwind_programs.begin(),
            image.unwind_programs.end(), address,
            [](uintptr_t value, const StaticUnwindProgram& program) {
                return value < program.begin;
            });
        if (found == image.unwind_programs.begin()) continue;
        --found;
        const auto& program = *found;
        if (address < program.begin || address >= program.end) continue;
        info->function_begin = program.begin;
        info->function_end = program.end;
        info->code_alignment = program.code_alignment;
        info->data_alignment = program.data_alignment;
        info->return_register = program.return_register;
        info->cie_instruction_size = program.cie_bytes.size();
        info->fde_instruction_size = program.fde_instruction_size;
        info->has_personality_augmentation = program.has_personality_augmentation;
        info->has_lsda_encoding = program.has_lsda_encoding;
        info->has_fde_augmentation = program.has_fde_augmentation;
        info->has_signal_frame = program.has_signal_frame;
        info->has_legacy_eh_augmentation = program.has_legacy_eh_augmentation;
        if (!cie_buffer && !fde_buffer && !cie_capacity && !fde_capacity) return 1;
        const size_t cie_size = program.cie_bytes.size();
        if (cie_capacity < cie_size ||
            fde_capacity < program.fde_instruction_size) return -1;
        if (program.mapped_fde.empty() && program.fde_instruction_size &&
            (!image.unwind_fde_storage ||
             program.fde_instruction_offset > image.unwind_fde_storage->size() ||
             program.fde_instruction_size > image.unwind_fde_storage->size() -
                 program.fde_instruction_offset))
            return -1;
        if (cie_size)
            std::memcpy(cie_buffer, program.cie_bytes.data(), cie_size);
        if (!program.mapped_fde.empty())
            std::memcpy(fde_buffer, program.mapped_fde.data(), program.mapped_fde.size());
        else if (program.fde_instruction_size)
            std::memcpy(fde_buffer,
                image.unwind_fde_storage->data() + program.fde_instruction_offset,
                program.fde_instruction_size);
        return 1;
    }
    return 0;
}

extern "C" BIONIC_API int winand_guest_jit_stage_unwind_info(
    const void* guest_entry, const void* frame_data, size_t frame_size,
    size_t fde_offset) {
    if (!guest_entry || !frame_data || frame_size < 16 ||
        frame_size > 16 * 1024 * 1024 || fde_offset >= frame_size)
        return -1;
    if (pending_shadow_unwind_info.active) return -1;
    try {
        std::vector<char> staged(static_cast<const char*>(frame_data),
            static_cast<const char*>(frame_data) + frame_size);
        pending_shadow_unwind_info.guest_begin = reinterpret_cast<uintptr_t>(guest_entry);
        pending_shadow_unwind_info.frame = std::move(staged);
        pending_shadow_unwind_info.fde_offset = fde_offset;
        pending_shadow_unwind_info.active = true;
        return 0;
    } catch (...) {
        return -1;
    }
}

extern "C" BIONIC_API void winand_guest_jit_cancel_staged_unwind_info(
    const void* guest_entry) {
    if (!pending_shadow_unwind_info.active ||
        pending_shadow_unwind_info.guest_begin != reinterpret_cast<uintptr_t>(guest_entry))
        return;
    pending_shadow_unwind_info = {};
}

extern "C" BIONIC_API int winand_guest_jit_find_unwind_info(
    const void* shadow_pc, void** fde, void** function_base) {
    if (fde) *fde = nullptr;
    if (function_base) *function_base = nullptr;
    if (!shadow_pc || !fde || !function_base) return -1;
    const auto address = reinterpret_cast<uintptr_t>(shadow_pc);
    std::shared_ptr<ShadowCode> owner;
    {
        std::lock_guard lock(published_unwind_ranges_mutex);
        auto found = published_unwind_ranges.upper_bound(address);
        if (found == published_unwind_ranges.begin()) return 0;
        --found;
        owner = found->second.lock();
        if (!owner || !owner->address || owner->unwind_frame.empty() ||
            address < reinterpret_cast<uintptr_t>(owner->address) ||
            address - reinterpret_cast<uintptr_t>(owner->address) >= owner->unwind_length)
            return 0;
        if (owner->unwind_fde_offset >= owner->unwind_frame.size()) return -1;
        *fde = owner->unwind_frame.data() + owner->unwind_fde_offset;
        *function_base = owner->address;
    }
    // The active guest execution lease owns the same ShadowCode. Release the
    // temporary strong reference only after dropping the registry mutex.
    return 1;
}

extern "C" BIONIC_API int winand_guest_jit_publish_image_code(
    const void* guest_entry, size_t source_size, void* shadow_address,
    size_t shadow_allocation_size, size_t translated_size,
    const winand_guest_pc_map_entry* pc_map, size_t pc_map_count,
    const size_t* instruction_entries, size_t instruction_entry_count,
    const winand_guest_control_flow_site* control_flow_sites,
    size_t control_flow_site_count) {
    return winand_guest_jit_publish_image_code_with_dispatcher(
        guest_entry, source_size, shadow_address, shadow_allocation_size,
        translated_size, pc_map, pc_map_count, instruction_entries,
        instruction_entry_count, control_flow_sites, control_flow_site_count,
        guest_control_flow_dispatcher.load(std::memory_order_acquire));
}

extern "C" BIONIC_API int winand_guest_jit_publish_image_code_with_dispatcher(
    const void* guest_entry, size_t source_size, void* shadow_address,
    size_t shadow_allocation_size, size_t translated_size,
    const winand_guest_pc_map_entry* pc_map, size_t pc_map_count,
    const size_t* instruction_entries, size_t instruction_entry_count,
    const winand_guest_control_flow_site* control_flow_sites,
    size_t control_flow_site_count, winand_guest_control_flow_dispatcher dispatcher) {
    return winand_guest_jit_publish_image_code_with_dispatcher_and_syscalls(
        guest_entry, source_size, shadow_address, shadow_allocation_size,
        translated_size, pc_map, pc_map_count, instruction_entries,
        instruction_entry_count, nullptr, 0, control_flow_sites,
        control_flow_site_count, dispatcher);
}

extern "C" BIONIC_API bool winand_guest_jit_has_image_shadow(
        const void* guest_entry, size_t source_size,
        winand_guest_control_flow_dispatcher dispatcher) {
    const auto begin = reinterpret_cast<uintptr_t>(guest_entry);
    std::lock_guard lock(mapping_mutex);
    const auto indexed_range = static_guest_code_ranges.find(begin);
    if (indexed_range == static_guest_code_ranges.end()) return false;
    const auto image = loaded_images.find(indexed_range->second.image_base);
    if (image == loaded_images.end()) return false;
    const auto& range = *indexed_range->second.range;
    if (range.end - range.begin != source_size) return false;
    const auto published = published_code_ranges.find(image->second.object_id);
    if (published == published_code_ranges.end()) return false;
    const auto entry = published->second.find(range.backing_begin);
    if (entry == published->second.end()) return false;
    const auto& current = entry->second;
    return current.generation == image->second.generation && current.shadow &&
        current.shadow->image_dispatcher == dispatcher &&
        current.shadow->source_guest_begin == begin &&
        current.shadow->source_instruction_length == source_size &&
        currently_immutable_readable(begin, source_size) &&
        std::memcmp(range.source_bytes.data(), guest_entry, source_size) == 0;
}

extern "C" BIONIC_API int winand_guest_jit_publish_image_code_with_dispatcher_and_syscalls(
    const void* guest_entry, size_t source_size, void* shadow_address,
    size_t shadow_allocation_size, size_t translated_size,
    const winand_guest_pc_map_entry* pc_map, size_t pc_map_count,
    const size_t* instruction_entries, size_t instruction_entry_count,
    const size_t* syscall_offsets, size_t syscall_site_count,
    const winand_guest_control_flow_site* control_flow_sites,
    size_t control_flow_site_count, winand_guest_control_flow_dispatcher dispatcher) {
    const auto guest_begin = reinterpret_cast<uintptr_t>(guest_entry);
    const auto shadow_begin = reinterpret_cast<uintptr_t>(shadow_address);
    if (!guest_begin || !source_size || source_size > UINTPTR_MAX - guest_begin ||
        !shadow_begin || !shadow_allocation_size ||
        shadow_allocation_size > UINTPTR_MAX - shadow_begin ||
        !translated_size || translated_size > shadow_allocation_size ||
        !pc_map || !pc_map_count || !instruction_entries || !instruction_entry_count ||
        (syscall_site_count && !syscall_offsets) ||
        (control_flow_site_count && !control_flow_sites))
        return -1;

    MEMORY_BASIC_INFORMATION shadow_region{};
    if (::VirtualQuery(shadow_address, &shadow_region, sizeof(shadow_region)) !=
			sizeof(shadow_region) || shadow_region.State != MEM_COMMIT ||
		(shadow_region.AllocationBase != shadow_address &&
			shadow_region.Type != MEM_PRIVATE) ||
        !currently_immutable_readable(guest_begin, source_size))
        return -1;
	const auto shadow_allocation_base = shadow_region.AllocationBase;
	const bool shadow_is_suballocation = shadow_allocation_base != shadow_address;
	uintptr_t verified_shadow_end = shadow_begin;
	if (shadow_allocation_size > UINTPTR_MAX - shadow_begin) return -1;
	const uintptr_t shadow_end = shadow_begin + shadow_allocation_size;
	while (verified_shadow_end < shadow_end) {
		MEMORY_BASIC_INFORMATION region{};
		if (::VirtualQuery(reinterpret_cast<const void*>(verified_shadow_end),
				&region, sizeof(region)) != sizeof(region) ||
			region.State != MEM_COMMIT ||
			region.AllocationBase != shadow_allocation_base ||
			region.Protect != PAGE_EXECUTE_READ ||
			!region.RegionSize ||
			region.RegionSize > UINTPTR_MAX -
				reinterpret_cast<uintptr_t>(region.BaseAddress))
			return -1;
		const uintptr_t region_end = reinterpret_cast<uintptr_t>(region.BaseAddress) +
			region.RegionSize;
		if (region_end <= verified_shadow_end) return -1;
		verified_shadow_end = (std::min)(region_end, shadow_end);
	}

    try {
        std::vector<winand_guest_pc_map_entry> copied_pc_map(
            pc_map, pc_map + pc_map_count);
        size_t shadow_covered = 0;
        size_t guest_covered = 0;
        for (const auto& entry : copied_pc_map) {
            if (!entry.shadow_length || entry.continuation > 1 ||
                (!entry.continuation && !entry.guest_length) ||
                (entry.continuation && (entry.guest_length || entry.linear ||
                    entry.guest_offset > source_size)) ||
                entry.shadow_offset != shadow_covered ||
                entry.guest_offset != guest_covered ||
                entry.shadow_length > translated_size - shadow_covered ||
                entry.guest_length > source_size - guest_covered ||
                entry.linear > 1 ||
                (entry.linear && entry.shadow_length != entry.guest_length))
                return -1;
            shadow_covered += entry.shadow_length;
            if (!entry.continuation) guest_covered += entry.guest_length;
        }
        if (shadow_covered != translated_size || guest_covered != source_size ||
            instruction_entries[0] != 0)
            return -1;
        for (size_t index = 0; index < instruction_entry_count; ++index) {
            size_t mapped_offset = 0;
            if (instruction_entries[index] >= source_size ||
                (index && instruction_entries[index - 1] >= instruction_entries[index]) ||
                !map_guest_offset_to_shadow(copied_pc_map,
                    instruction_entries[index], mapped_offset) ||
                mapped_offset >= translated_size)
                return -1;
        }

        std::vector<uintptr_t> syscall_shadow_sites;
        syscall_shadow_sites.reserve(syscall_site_count);
        for (size_t index = 0; index < syscall_site_count; ++index) {
            const size_t source_offset = syscall_offsets[index];
            size_t mapped_offset = 0;
            if (source_offset >= source_size || source_size - source_offset < 2 ||
                (index && syscall_offsets[index - 1] >= source_offset) ||
                !std::binary_search(instruction_entries,
                    instruction_entries + instruction_entry_count, source_offset) ||
                !map_guest_offset_to_shadow(copied_pc_map, source_offset, mapped_offset) ||
                mapped_offset > translated_size || translated_size - mapped_offset < 2 ||
                shadow_begin > UINTPTR_MAX - mapped_offset)
                return -1;
            const auto* source = reinterpret_cast<const uint8_t*>(guest_entry) + source_offset;
            const auto* shadow = reinterpret_cast<const uint8_t*>(shadow_address) + mapped_offset;
            if (source[0] != 0x0f || source[1] != 0x05 ||
                shadow[0] != 0x0f || shadow[1] != 0x0b)
                return -1;
            const auto address = shadow_begin + mapped_offset;
            if (std::ranges::find(syscall_shadow_sites, address) !=
                    syscall_shadow_sites.end())
                return -1;
            syscall_shadow_sites.push_back(address);
        }
        if (syscall_site_count && !ensure_dynamic_syscall_handler()) return -1;

        std::vector<uintptr_t> control_flow_shadow_sites;
        control_flow_shadow_sites.reserve(control_flow_site_count);
        for (size_t index = 0; index < control_flow_site_count; ++index) {
            const auto& site = control_flow_sites[index];
            size_t mapped_offset = 0;
            if (!site.instruction_length || site.instruction_length > 15 ||
                site.instruction_offset >= source_size ||
                site.instruction_length > source_size - site.instruction_offset ||
                (site.kind < 1 || site.kind > 6) ||
                !std::binary_search(instruction_entries,
                    instruction_entries + instruction_entry_count,
                    site.instruction_offset) ||
                !map_guest_offset_to_shadow(copied_pc_map,
                    site.instruction_offset, mapped_offset) ||
                mapped_offset != site.shadow_offset ||
                site.shadow_offset > translated_size ||
                translated_size - site.shadow_offset < 2 ||
                shadow_begin > UINTPTR_MAX - site.shadow_offset ||
                !std::ranges::equal(
                    std::span<const uint8_t>(
                        reinterpret_cast<const uint8_t*>(shadow_address) +
                            site.shadow_offset, 2),
                    std::array<uint8_t, 2>{0x0f, 0x0b}))
                return -1;
            const auto address = shadow_begin + site.shadow_offset;
            if (std::ranges::find(control_flow_shadow_sites, address) !=
                    control_flow_shadow_sites.end() ||
                std::ranges::find(syscall_shadow_sites, address) !=
                    syscall_shadow_sites.end())
                return -1;
            control_flow_shadow_sites.push_back(address);
        }
        if (control_flow_site_count && (!dispatcher || !ensure_dynamic_control_flow_handler()))
            return -1;

        auto shadow = std::make_shared<ShadowCode>();
        shadow->image_dispatcher = dispatcher;
        shadow->length = shadow_allocation_size;
		shadow->decommit_on_release = shadow_is_suballocation;
        shadow->registered_length = translated_size;
        shadow->source_instruction_length = source_size;
        shadow->source_guest_begin = guest_begin;
        shadow->pc_map = copied_pc_map;
        shadow->instruction_entries.assign(
            instruction_entries, instruction_entries + instruction_entry_count);
        shadow->source_bytes.resize(source_size);
        std::memcpy(shadow->source_bytes.data(), guest_entry, source_size);
        if (pending_shadow_unwind_info.active) {
            if (pending_shadow_unwind_info.guest_begin != guest_begin) return -1;
            size_t unwind_length = 0;
            if (!validate_shadow_unwind_frame(pending_shadow_unwind_info.frame,
                    pending_shadow_unwind_info.fde_offset, shadow_begin, translated_size,
                    unwind_length)) return -1;
            shadow->unwind_frame = std::move(pending_shadow_unwind_info.frame);
            shadow->unwind_fde_offset = pending_shadow_unwind_info.fde_offset;
            shadow->unwind_length = unwind_length;
            pending_shadow_unwind_info = {};
        }

        std::lock_guard lock(mapping_mutex);
        const auto indexed_range = static_guest_code_ranges.find(guest_begin);
        if (indexed_range == static_guest_code_ranges.end()) return -1;
        const auto image = loaded_images.find(indexed_range->second.image_base);
        if (image == loaded_images.end()) return -1;
        const auto& code_range = *indexed_range->second.range;
        if (code_range.end - code_range.begin != source_size ||
            code_range.source_bytes.size() != source_size ||
            shadow->source_bytes != code_range.source_bytes ||
            std::memcmp(code_range.source_bytes.data(), guest_entry, source_size) != 0)
            return -1;

        auto& ranges = published_code_ranges[image->second.object_id];
        const auto existing = ranges.find(code_range.backing_begin);
        if (existing != ranges.end()) {
            // A duplicate request is idempotent only for the exact already
            // published shadow and generation. Silently accepting a second
            // shadow for the same source range would make publication order
            // observable and could discard the caller's translated image.
            return existing->second.end == code_range.backing_begin + source_size &&
                existing->second.shadow && existing->second.shadow->address == shadow_address &&
                existing->second.generation == image->second.generation &&
                existing->second.shadow->source_bytes == code_range.source_bytes ? 1 : -1;
        }
        if (published_ranges_overlap(ranges, code_range.backing_begin,
                code_range.backing_begin + source_size))
            return -1;

        shadow->source_backing_begin = code_range.backing_begin;
        // Allocate all rollback bookkeeping before the first registry
        // mutation. Once the source-to-shadow record is installed, every
        // subsequent failure must remove all staged metadata before the
        // mapping lock is released.
        std::vector<uintptr_t> registered_sites;
        registered_sites.reserve(control_flow_shadow_sites.size());
        std::vector<uintptr_t> registered_syscall_sites;
        registered_syscall_sites.reserve(syscall_shadow_sites.size());
        bool shadow_range_registered = false;
        bool code_range_inserted = false;
        bool unwind_range_registered = false;
        bool publication_committed = false;
        const auto rollback_publication = [&]() noexcept {
            if (publication_committed) return;
            if (!registered_sites.empty()) {
                const std::lock_guard trap_lock(dynamic_control_flow_traps_mutex);
                for (const auto site : registered_sites)
                    dynamic_control_flow_traps.erase(site);
            }
            if (!registered_syscall_sites.empty()) {
                const std::lock_guard trap_lock(dynamic_syscall_traps_mutex);
                for (const auto site : registered_syscall_sites)
                    dynamic_syscall_traps.erase(site);
            }
            if (unwind_range_registered) {
                const std::lock_guard unwind_lock(published_unwind_ranges_mutex);
                const auto found = published_unwind_ranges.find(shadow_begin);
                if (found != published_unwind_ranges.end()) {
                    const auto owner = found->second.lock();
                    if (!owner || owner.get() == shadow.get())
                        published_unwind_ranges.erase(found);
                }
            }
            if (code_range_inserted) {
                erase_published_code_ranges_for_shadow(ranges, shadow);
            }
            if (shadow_range_registered)
                winand_unregister_guest_shadow_range(shadow_address, translated_size);
        };
        struct PublicationRollback final {
            decltype(rollback_publication)& rollback;
            ~PublicationRollback() { rollback(); }
        } rollback{rollback_publication};

        if (winand_register_guest_shadow_range_mapped(shadow_address,
                translated_size, guest_begin, source_size,
                image->second.object_id, code_range.backing_begin,
                image->second.generation, copied_pc_map.data(), copied_pc_map.size()) != 0)
            return -1;
        shadow_range_registered = true;
        if (!insert_published_code_range(ranges,
                {code_range.backing_begin, code_range.backing_begin + source_size,
                 image->second.generation, code_range.backing_begin,
                 code_range.backing_begin + source_size, shadow}))
            return -1;
        code_range_inserted = true;
        bool syscall_sites_registered = true;
        try {
            const std::lock_guard trap_lock(dynamic_syscall_traps_mutex);
            for (size_t index = 0; index < syscall_site_count; ++index) {
                size_t mapped_offset = 0;
                if (!map_guest_offset_to_shadow(copied_pc_map,
                        syscall_offsets[index], mapped_offset)) {
                    syscall_sites_registered = false;
                    break;
                }
                const auto site_address = syscall_shadow_sites[index];
                if (code_range.backing_begin > UINT64_MAX - syscall_offsets[index]) {
                    syscall_sites_registered = false;
                    break;
                }
                const uint64_t backing_offset = code_range.backing_begin +
                    syscall_offsets[index];
                const auto [entry, inserted] = dynamic_syscall_traps.emplace(
                    site_address, DynamicSyscallTrap{image->second.object_id,
                        backing_offset, image->second.generation});
                (void)entry;
                if (!inserted) {
                    syscall_sites_registered = false;
                    break;
                }
                registered_syscall_sites.push_back(site_address);
            }
        } catch (...) {
            syscall_sites_registered = false;
        }
        if (!syscall_sites_registered) return -1;
        bool sites_registered = true;
        try {
            const std::lock_guard trap_lock(dynamic_control_flow_traps_mutex);
            for (size_t index = 0; index < control_flow_site_count; ++index) {
                const auto& site = control_flow_sites[index];
                const uint64_t backing_offset = code_range.backing_begin +
                    site.instruction_offset;
                const auto [entry, inserted] = dynamic_control_flow_traps.emplace(
                    control_flow_shadow_sites[index], DynamicControlFlowTrap{
                        image->second.object_id, backing_offset,
                        image->second.generation, site.instruction_offset,
                        site.instruction_length, site.kind});
                (void)entry;
                if (!inserted) {
                    sites_registered = false;
                    break;
                }
                registered_sites.push_back(control_flow_shadow_sites[index]);
            }
        } catch (...) {
            sites_registered = false;
        }
        if (!sites_registered) return -1;
        if (!winand_activate_guest_shadow_range(shadow_address, translated_size))
            return -1;
        if (!shadow->unwind_frame.empty()) {
            std::lock_guard unwind_lock(published_unwind_ranges_mutex);
            if (!published_unwind_ranges.emplace(shadow_begin, shadow).second)
                return -1;
            unwind_range_registered = true;
        }
        shadow->syscall_sites = std::move(syscall_shadow_sites);
        shadow->control_flow_sites = std::move(control_flow_shadow_sites);
        shadow->address = shadow_address;
        shadow->registered_length = translated_size;
        publication_committed = true;
        return 0;
    } catch (const std::bad_alloc&) {
        return -1;
    }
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
            uint64_t shared_object_id = 0;
            file.value = bionic::vfs::duplicate_mapping_file(fd, open_flags, section_size,
                section_protection, shared_object_id, static_cast<uint64_t>(offset),
                rounded, protection, region.path);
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
                if (shared_object_id)
                    region.shared_object_id = shared_object_id;
                if (region.path.starts_with("/dev/ashmem/") &&
                    !region.shared_object_id)
                    return map_failure(5);
            } else if (section_protection & PROT_EXEC) {
                // memfd is used by ART for dual-view JIT code. Create each
                // section with execute rights so separate writable and RX
                // views of the same backing file can coexist.
                executable = true;
            }
            if (shared && !region.shared_object_id &&
                (!region.device || !region.inode))
                return map_failure(5);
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
        const DWORD maximum_page = page_protection(maximum, copy);
        if (ashmem) {
            object.value = file.value;
            file.value = INVALID_HANDLE_VALUE;
        } else {
            object.value = CreateFileMappingW(file.value, nullptr, maximum_page,
                static_cast<DWORD>(object_size >> 32), static_cast<DWORD>(object_size), nullptr);
        }
        if (!object.value) return map_failure(memory_error(GetLastError()));
        view_access = copy ? FILE_MAP_COPY : writable ? FILE_MAP_WRITE : FILE_MAP_READ;
    }

    std::unique_lock lock(mapping_mutex);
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
        std::vector<GuestProtectionRange> updated_guest_protections;
        if (!replace_guest_protection(*reservation, requested, rounded, protection,
                                      updated_guest_protections))
            return map_failure(12);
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
        const_cast<Mapping*>(reservation)->guest_protections =
            std::move(updated_guest_protections);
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

        std::vector<GuestProtectionRange> prefix_guest_protections;
        try {
            prefix_guest_protections = existing->second.guest_protections;
        } catch (const std::bad_alloc&) {
            return map_failure(12);
        }
        if (!truncate_guest_protections(prefix_guest_protections,
                                        existing->second.length,
                                        requested - reservation->region.start))
            return map_failure(22);

        if (existing->second.jit_backing_object) {
            if (!retire_mapping_code_range(existing, existing->first,
                    requested, rounded, lock))
                return map_failure(errno ? errno : 12);
            reservation = &existing->second;
        } else {
            existing->second.jit_published = false;
            bump_exec_generation(existing->second);
        }

        DWORD old_protection = 0;
        if (!VirtualProtect(address, rounded, page_protection(protection, copy),
                            &old_protection))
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
        tail.guest_protections.clear();
        try {
            tail.guest_protections.push_back({0, rounded, protection});
        } catch (const std::bad_alloc&) {
            VirtualProtect(address, rounded, old_protection, &old_protection);
            return map_failure(12);
        }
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
        existing->second.guest_protections =
            std::move(prefix_guest_protections);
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
                    std::move(region), truncate_file, {}, {}};
    try {
        mapping.guest_protections.push_back({0, rounded, protection});
    } catch (const std::bad_alloc&) {
        release(mapping);
        close_mapping_file(mapping);
        return map_failure(12);
    }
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
    if ((protection & PROT_WRITE) && object_range_overlaps_published(
            mapping.jit_backing_object, mapping.jit_backing_offset, mapping.length)) {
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

    std::unique_lock lock(mapping_mutex);
    auto entry = mappings.find(start);
    if (entry == mappings.end() || entry->second.length != old_length) return map_failure(14);
    auto* mapping = &entry->second;
    if (old_length == new_length) return address;
    // Shrinking is safe after the removed executable interval is retired;
    // its sealed pages are restored by that retirement. Growth and relocation
    // still reject a mapping with live sealed aliases.
    if (new_length > old_length && !mapping->sealed_write_ranges.empty())
        return map_failure(13);
    if (mapping->section) return map_failure(95);
    auto* bytes = static_cast<unsigned char*>(address);
    if (new_length < old_length) {
        std::vector<GuestProtectionRange> truncated_guest_protections;
        try {
            truncated_guest_protections = mapping->guest_protections;
        } catch (const std::bad_alloc&) {
            return map_failure(12);
        }
        if (!truncate_guest_protections(truncated_guest_protections, old_length, new_length))
            return map_failure(22);
        const size_t removed_length = old_length - new_length;
        const uintptr_t removed_start = start + new_length;
        if (guest_range_has_execute(*mapping, removed_start, removed_length) &&
            mapping->jit_backing_object) {
            if (!retire_mapping_code_range(entry, start, removed_start,
                    removed_length, lock))
                return map_failure(errno ? errno : 12);
            mapping = &entry->second;
        }
        if (!VirtualFree(bytes + new_length, removed_length, MEM_DECOMMIT))
            return map_failure(memory_error(GetLastError()));
        mapping->guest_protections = std::move(truncated_guest_protections);
        mapping->length = new_length;
        mapping->region.end = start + new_length;
        if (guest_range_has_execute(*mapping, start, new_length) &&
            !mapping->jit_backing_object)
            bump_exec_generation(*mapping);
        return address;
    }

    MEMORY_BASIC_INFORMATION original{};
    for (uintptr_t cursor = start; cursor < start + old_length;) {
        if (!VirtualQuery(reinterpret_cast<void*>(cursor), &original, sizeof(original)) ||
            original.State != MEM_COMMIT || original.AllocationBase != mapping->base)
            return map_failure(95);
        const auto protection = original.Protect & 0xff;
        if (protection != PAGE_READWRITE && protection != PAGE_EXECUTE_READWRITE &&
            protection != PAGE_READONLY && protection != PAGE_EXECUTE_READ)
            return map_failure(95);
        const auto region_end = reinterpret_cast<uintptr_t>(original.BaseAddress) +
            original.RegionSize;
        if (region_end <= cursor) return map_failure(95);
        cursor = std::min(start + old_length, region_end);
    }
    std::vector<GuestProtectionRange> extended_guest_protections;
    if (!extend_guest_protections(*mapping, new_length, extended_guest_protections))
        return map_failure(12);
    MEMORY_BASIC_INFORMATION tail{};
    if (VirtualQuery(bytes + old_length, &tail, sizeof(tail)) &&
        tail.AllocationBase == address && tail.State == MEM_RESERVE &&
        tail.RegionSize >= new_length - old_length &&
        VirtualAlloc(bytes + old_length, new_length - old_length,
                     MEM_COMMIT, PAGE_READWRITE)) {
        const auto& extension = extended_guest_protections.back();
        DWORD ignored = 0;
        if (!VirtualProtect(bytes + old_length, new_length - old_length,
                            page_protection(extension.protection, mapping->copy), &ignored)) {
            const DWORD error = GetLastError();
            VirtualFree(bytes + old_length, new_length - old_length, MEM_DECOMMIT);
            return map_failure(memory_error(error));
        }
        if ((extension.protection & PROT_EXEC) &&
            !FlushInstructionCache(GetCurrentProcess(), bytes + old_length,
                                   new_length - old_length)) {
            const DWORD error = GetLastError();
            VirtualFree(bytes + old_length, new_length - old_length, MEM_DECOMMIT);
            return map_failure(memory_error(error));
        }
        if (guest_range_has_execute(*mapping, start, old_length) && mapping->jit_backing_object) {
            const auto expected_base = mapping->base;
            const auto expected_object = mapping->jit_backing_object;
            const auto expected_backing = mapping->jit_backing_offset;
            if (!advance_object_generation_for_range(expected_object, 0, 0, lock)) {
                VirtualFree(bytes + old_length, new_length - old_length, MEM_DECOMMIT);
                return map_failure(errno ? errno : 12);
            }
            entry = mappings.find(start);
            if (entry == mappings.end() || entry->second.base != expected_base ||
                entry->second.length != old_length ||
                entry->second.jit_backing_object != expected_object ||
                entry->second.jit_backing_offset != expected_backing) {
                VirtualFree(bytes + old_length, new_length - old_length, MEM_DECOMMIT);
                return map_failure(11);
            }
            mapping = &entry->second;
        }
        mapping->guest_protections = std::move(extended_guest_protections);
        mapping->length = new_length;
        mapping->region.end = start + new_length;
        if (guest_range_has_execute(*mapping, start, old_length) && !mapping->jit_backing_object)
            bump_exec_generation(*mapping);
        return address;
    }
    if (!(flags & MREMAP_MAYMOVE)) return map_failure(12);

    void* replacement = VirtualAlloc(nullptr, new_length, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!replacement) return map_failure(memory_error(GetLastError()));
    std::memcpy(replacement, address, old_length);
    for (const auto& range : extended_guest_protections) {
        DWORD ignored = 0;
        auto* range_start = static_cast<unsigned char*>(replacement) + range.begin;
        const size_t range_length = range.end - range.begin;
        if (!VirtualProtect(range_start, range_length,
                            page_protection(range.protection, mapping->copy), &ignored) ||
            ((range.protection & PROT_EXEC) &&
             !FlushInstructionCache(GetCurrentProcess(), range_start, range_length))) {
            const DWORD error = GetLastError();
            VirtualFree(replacement, 0, MEM_RELEASE);
            return map_failure(memory_error(error));
        }
    }
    if (guest_range_has_execute(*mapping, start, old_length) && mapping->jit_backing_object) {
        const auto expected_base = mapping->base;
        const auto expected_object = mapping->jit_backing_object;
        const auto expected_backing = mapping->jit_backing_offset;
        if (!advance_object_generation_for_range(expected_object, 0, 0, lock)) {
            const auto error = errno;
            VirtualFree(replacement, 0, MEM_RELEASE);
            return map_failure(error ? error : 12);
        }
        entry = mappings.find(start);
        if (entry == mappings.end() || entry->second.base != expected_base ||
            entry->second.length != old_length ||
            entry->second.jit_backing_object != expected_object ||
            entry->second.jit_backing_offset != expected_backing) {
            VirtualFree(replacement, 0, MEM_RELEASE);
            return map_failure(11);
        }
        mapping = &entry->second;
    }
    if (!release(*mapping)) {
        const auto error = GetLastError();
        VirtualFree(replacement, 0, MEM_RELEASE);
        return map_failure(memory_error(error));
    }
    auto node = mappings.extract(entry);
    node.key() = reinterpret_cast<uintptr_t>(replacement);
    node.mapped().base = replacement;
    node.mapped().guest_protections = std::move(extended_guest_protections);
    node.mapped().length = new_length;
    node.mapped().region.start = node.key();
    node.mapped().region.end = node.key() + new_length;
    if (guest_range_has_execute(node.mapped(), node.key(), old_length) &&
        !node.mapped().jit_backing_object)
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
    auto* mapping = &entry->second;
    const size_t offset = start - entry->first;
    if (offset >= mapping->length ||
        (offset == 0 ? rounded > mapping->length : rounded != mapping->length - offset))
        return fail(22);
    if ((offset || rounded < mapping->length) &&
        !guest_range_has_execute(*mapping, start, rounded)) {
        // A non-executable alias cannot partially unmap a sealed page until
        // its executable peer retires the page. Executable ranges may do so:
        // the exact removed interval is retired below before decommit.
        const uintptr_t unmap_end = start + rounded;
        for (const auto& sealed : mapping->sealed_write_ranges) {
            const auto sealed_start = reinterpret_cast<uintptr_t>(sealed.address);
            const auto sealed_end = sealed_start + sealed.length;
            if (start < sealed_end && sealed_start < unmap_end) return fail(13);
        }
    }
    if (!offset && rounded < mapping->length) {
        if (mapping->section) return fail(95);
        std::vector<GuestProtectionRange> suffix_guest_protections;
        try {
            suffix_guest_protections = mapping->guest_protections;
        } catch (const std::bad_alloc&) {
            return fail(12);
        }
        const size_t suffix_length = mapping->length - rounded;
        if (!truncate_guest_protections(suffix_guest_protections, mapping->length,
                                        suffix_length, rounded))
            return fail(22);
        if (guest_range_has_execute(*mapping, start, rounded) && mapping->jit_backing_object) {
            if (!retire_mapping_code_range(entry, entry->first, start, rounded, lock))
                return fail(errno ? errno : 12);
            mapping = &entry->second;
        }
        if (!VirtualFree(address, rounded, MEM_DECOMMIT))
            return fail(memory_error(GetLastError()));
        auto node = mappings.extract(entry);
        node.key() = start + rounded;
        node.mapped().length -= rounded;
        node.mapped().region.start += rounded;
        node.mapped().region.offset += rounded;
        node.mapped().jit_backing_offset += rounded;
        node.mapped().guest_protections =
            std::move(suffix_guest_protections);
        if (node.mapped().executable && !node.mapped().jit_backing_object)
            bump_exec_generation(node.mapped());
        mappings.insert(std::move(node));
        return 0;
    }
    if (offset) {
        if (mapping->section) return fail(95);
        std::vector<GuestProtectionRange> prefix_guest_protections;
        try {
            prefix_guest_protections = mapping->guest_protections;
        } catch (const std::bad_alloc&) {
            return fail(12);
        }
        if (!truncate_guest_protections(prefix_guest_protections, mapping->length, offset))
            return fail(22);
        if (guest_range_has_execute(*mapping, start, rounded) && mapping->jit_backing_object) {
            if (!retire_mapping_code_range(entry, entry->first, start, rounded, lock))
                return fail(errno ? errno : 12);
            mapping = &entry->second;
        }
        if (!VirtualFree(address, rounded, MEM_DECOMMIT)) return fail(memory_error(GetLastError()));
        // The host reservation remains until the guest unmaps the surviving prefix.
        mapping->length = offset;
        mapping->region.end = start;
        mapping->guest_protections =
            std::move(prefix_guest_protections);
        if (guest_range_has_execute(*mapping, mapping->region.start, mapping->length) &&
            !mapping->jit_backing_object)
            bump_exec_generation(*mapping);
        return 0;
    }
    if (guest_range_has_execute(*mapping, start, rounded) && mapping->jit_backing_object) {
        if (!retire_mapping_code_range(entry, entry->first, start, rounded, lock))
            return fail(errno ? errno : 12);
        mapping = &entry->second;
    }
    if (!release(*mapping)) return fail(memory_error(GetLastError()));
    Mapping released = std::move(*mapping);
    for (const auto& sealed : released.sealed_write_ranges)
        unregister_sealed_write_page_range(released.jit_backing_object, sealed);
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
    std::unique_lock lock(mapping_mutex);
    const auto* mapping = containing(start, rounded);
    if (!mapping) return protect_current_stack_reserve(address, rounded, protection) ? 0 : fail(12);
    const auto end = start + rounded;
    std::vector<GuestProtectionRange> updated_guest_protections;
    if (!replace_guest_protection(*mapping, start, rounded, protection,
                                  updated_guest_protections))
        return fail(12);
    const bool was_executable = currently_executable(start, rounded);
    const bool was_guest_executable = guest_range_has_execute(*mapping, start, rounded);
    const bool will_be_executable = (protection & PROT_EXEC) != 0;
    bool generation_invalidated = false;
    if (was_guest_executable && !(protection & PROT_EXEC) && mapping->executable) {
        // Removing guest execute permission withdraws the published generation
        // before the requested host protection is applied. This also keeps a
        // write upgrade from reopening aliases while stale code remains valid.
        if (mapping->jit_backing_object) {
            uint64_t backing_start = 0;
            if (!mapping_backing_range(*mapping, start, rounded, backing_start))
                return fail(75);
            if (object_range_overlaps_published(mapping->jit_backing_object,
                                                backing_start, rounded)) {
                const auto mapping_key = mapping->region.start;
                auto entry = mappings.find(mapping_key);
                if (entry == mappings.end() || &entry->second != mapping)
                    return fail(11);
                if (!retire_mapping_code_range(entry, mapping_key, start, rounded, lock))
                    return fail(errno ? errno : 75);
                mapping = &entry->second;
                generation_invalidated = true;
            }
        } else {
            auto* mutable_mapping = const_cast<Mapping*>(mapping);
            bump_exec_generation(*mutable_mapping);
            mutable_mapping->jit_published = false;
            generation_invalidated = true;
        }
    }
    if (protection & PROT_WRITE) {
        for (const auto& sealed : mapping->sealed_write_ranges) {
            const auto sealed_start = reinterpret_cast<uintptr_t>(sealed.address);
            const auto sealed_end = sealed_start + sealed.length;
            if (start < sealed_end && sealed_start < end) return fail(13);
        }
    }
    if (protection & PROT_WRITE) {
        uint64_t backing_start = 0;
        if (!mapping_backing_range(*mapping, start, rounded, backing_start))
            return fail(75);
        const uint64_t page_size = system_info().dwPageSize;
        const uint64_t page_mask = page_size - 1;
        const uint64_t page_begin = backing_start & ~page_mask;
        const uint64_t request_end = backing_start + rounded;
        if (request_end > UINT64_MAX - page_mask) return fail(75);
        const uint64_t page_end = (request_end + page_mask) & ~page_mask;
        if (object_range_overlaps_published(mapping->jit_backing_object,
                                            page_begin, page_end - page_begin))
            return fail(13);
    }
    if (((protection & PROT_READ) && !mapping->readable) ||
        ((protection & PROT_WRITE) && !mapping->writable) ||
        ((protection & PROT_EXEC) && !mapping->executable)) return fail(13);
    const auto translator = guest_jit_translator.load(std::memory_order_acquire);
    if (will_be_executable && !translator) return fail(95);
    if (will_be_executable && translator) {
        if (protection & PROT_WRITE) return fail(13);
        if (mapping->jit_backing_object) {
            uint64_t backing_start = 0;
            if (!mapping_backing_range(*mapping, start, rounded, backing_start))
                return fail(75);
            if (object_range_is_fully_published(mapping->jit_backing_object, backing_start,
                                               rounded)) {
                DWORD old_protection = 0;
                if (!VirtualProtect(address, rounded,
                                    readonly_protection(page_protection(protection, mapping->copy)),
                                    &old_protection))
                    return fail(memory_error(GetLastError()));
                if (!register_dynamic_syscall_aliases_locked(*mapping, start, rounded)) {
                    DWORD ignored = 0;
                    VirtualProtect(address, rounded, old_protection, &ignored);
                    return fail(12);
                }
                const_cast<Mapping*>(mapping)->guest_protections =
                    std::move(updated_guest_protections);
                return 0;
            }
        }
        auto* mutable_mapping = const_cast<Mapping*>(mapping);
        if (!publish_guest_code_locked(mutable_mapping, lock, start, rounded, rounded, false, true,
                                       page_protection(protection, mapping->copy)))
            return -1;
        mutable_mapping->guest_protections = std::move(updated_guest_protections);
        return 0;
    }
    if (will_be_executable && !was_executable &&
        !FlushInstructionCache(GetCurrentProcess(), address, rounded))
        return fail(memory_error(GetLastError()));
    if (mapping->executable && was_guest_executable != will_be_executable &&
        !generation_invalidated) {
        if (mapping->jit_backing_object) {
            uint64_t backing_start = 0;
            if (!mapping_backing_range(*mapping, start, rounded, backing_start))
                return fail(75);
            const auto mapping_key = mapping->region.start;
            auto entry = mappings.find(mapping_key);
            if (entry == mappings.end() || &entry->second != mapping)
                return fail(11);
            if (!retire_mapping_code_range(entry, mapping_key, start, rounded, lock))
                return fail(errno ? errno : 75);
            mapping = &entry->second;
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
    const_cast<Mapping*>(mapping)->guest_protections =
        std::move(updated_guest_protections);
    return 0;
}

int msync(void* address, size_t length, int flags) {
    const auto start = reinterpret_cast<uintptr_t>(address);
    if (start % system_info().dwPageSize || (flags & ~(MS_ASYNC | MS_SYNC | MS_INVALIDATE)) ||
        ((flags & MS_ASYNC) && (flags & MS_SYNC))) return fail(22);
    if (!length) return 0;
    size_t rounded;
    if (!round_length(length, rounded)) return fail(12);
    std::unique_lock lock(mapping_mutex);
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
            if (object_range_overlaps_published(mapping->jit_backing_object,
                                                backing_start, rounded)) {
                const auto mapping_key = mapping->region.start;
                auto entry = mappings.find(mapping_key);
                if (entry == mappings.end() || &entry->second != mapping)
                    return fail(11);
                if (!retire_mapping_code_range(entry, mapping_key, start, rounded, lock))
                    return fail(errno ? errno : 75);
                mapping = &entry->second;
            }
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

    std::unique_lock lock(mapping_mutex);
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
            if (object_range_overlaps_published(mapping->jit_backing_object,
                                                backing_start, rounded)) {
                const auto mapping_key = mapping->region.start;
                auto entry = mappings.find(mapping_key);
                if (entry == mappings.end() || &entry->second != mapping)
                    return fail(11);
                if (!retire_mapping_code_range(entry, mapping_key, start, rounded, lock))
                    return fail(errno ? errno : 75);
                mapping = &entry->second;
            }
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

MappedFileMutationGuard::MappedFileMutationGuard(HANDLE file) noexcept {
    try {
        lock_ = std::unique_lock<std::mutex>(::mapping_mutex);
        if (!file || file == INVALID_HANDLE_VALUE || GetFileType(file) != FILE_TYPE_DISK)
            return;

        BY_HANDLE_FILE_INFORMATION identity{};
        if (!GetFileInformationByHandle(file, &identity)) {
            error_ = ::memory_error(GetLastError());
            return;
        }
        const uint64_t device = identity.dwVolumeSerialNumber;
        const uint64_t inode = (static_cast<uint64_t>(identity.nFileIndexHigh) << 32) |
                               identity.nFileIndexLow;
        if (!device || !inode) {
            error_ = 95;
            return;
        }

        std::vector<uint64_t> objects;
        for (const auto& [address, mapping] : ::mappings) {
            static_cast<void>(address);
            if (mapping.region.device != device || mapping.region.inode != inode ||
                !mapping.jit_backing_object)
                continue;
            const auto ranges = ::published_code_ranges.find(mapping.jit_backing_object);
            if (ranges == ::published_code_ranges.end() || ranges->second.empty()) continue;
            if (std::ranges::find(objects, mapping.jit_backing_object) == objects.end())
                objects.push_back(mapping.jit_backing_object);
        }

        for (const uint64_t object_id : objects) {
            const auto ranges = ::published_code_ranges.find(object_id);
            if (ranges == ::published_code_ranges.end() || ranges->second.empty()) continue;
            const uint64_t begin = ranges->second.begin()->second.begin;
            const uint64_t end = ranges->second.rbegin()->second.end;
            if (end <= begin || !::advance_object_generation_for_range(
                    object_id, begin, end - begin, lock_, false)) {
                error_ = errno ? errno : 16;
                return;
            }
            if (!::restore_object_writable_aliases(object_id)) {
                error_ = 13;
                return;
            }
        }
    } catch (const std::bad_alloc&) {
        error_ = 12;
    } catch (...) {
        error_ = 5;
    }
}

MappedFileMutationGuard::~MappedFileMutationGuard() = default;

MappedFileMutationGuard::operator bool() const noexcept {
    return lock_.owns_lock() && error_ == 0;
}

int MappedFileMutationGuard::error() const noexcept { return error_; }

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

bool currently_immutable_readable(uintptr_t start, size_t length) {
    if (!start || !length || length > UINTPTR_MAX - start) return false;
    const uintptr_t end = start + length;
    for (uintptr_t cursor = start; cursor < end;) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<void*>(cursor), &info, sizeof(info)) ||
            info.State != MEM_COMMIT)
            return false;
        const DWORD protection = info.Protect & 0xff;
        if (protection != PAGE_READONLY && protection != PAGE_EXECUTE_READ)
            return false;
        const uintptr_t region_end = reinterpret_cast<uintptr_t>(info.BaseAddress) +
            info.RegionSize;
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

bool translate_guest_code_locked(uintptr_t start, size_t instruction_length,
                                 void* shadow_buffer, size_t shadow_capacity,
                                 size_t& translated_length,
                                 DynamicTranslationContext& context) {
    const auto translator = guest_jit_translator.load(std::memory_order_acquire);
    if (!translator) return fail(95), false;
    if (!shadow_buffer) return fail(13), false;
    if (active_translation_context) return fail(35), false;
    active_translation_context = &context;
    translated_length = 0;
    int result = -1;
    try {
        result = translator(reinterpret_cast<void*>(start), shadow_buffer,
                            shadow_capacity, instruction_length,
                            &translated_length);
    } catch (...) {
        active_translation_context = nullptr;
        return fail(95), false;
    }
    active_translation_context = nullptr;
    if (result != 0 || translated_length == 0 || translated_length > shadow_capacity)
        return fail(95), false;
    if (context.pc_map.empty() && translated_length == instruction_length) {
        try {
            context.pc_map.push_back({0, translated_length, 0, instruction_length, 1, 0});
        } catch (const std::bad_alloc&) {
            return fail(12), false;
        }
    }
    size_t shadow_covered = 0;
    size_t guest_covered = 0;
    for (const auto& entry : context.pc_map) {
        if (!entry.shadow_length || entry.continuation > 1 ||
            (!entry.continuation && !entry.guest_length) ||
            (entry.continuation && (entry.guest_length || entry.linear ||
                entry.guest_offset > instruction_length)) ||
            entry.shadow_offset != shadow_covered || entry.guest_offset != guest_covered ||
            shadow_covered > translated_length ||
            entry.shadow_length > translated_length - shadow_covered ||
            guest_covered > instruction_length ||
            entry.guest_length > instruction_length - guest_covered ||
            (entry.linear && entry.shadow_length != entry.guest_length))
            return fail(95), false;
        shadow_covered += entry.shadow_length;
        if (!entry.continuation) guest_covered += entry.guest_length;
    }
    if (shadow_covered != translated_length || guest_covered != instruction_length)
        return fail(95), false;
    if (context.instruction_entries.empty() ||
        context.instruction_entries.front() != 0)
        return fail(95), false;
    size_t previous_entry = 0;
    for (size_t index = 0; index < context.instruction_entries.size(); ++index) {
        const size_t entry = context.instruction_entries[index];
        size_t shadow_entry = 0;
        if (entry >= instruction_length || (index && entry <= previous_entry) ||
            !map_guest_offset_to_shadow(context.pc_map, entry, shadow_entry) ||
            shadow_entry >= translated_length)
            return fail(95), false;
        previous_entry = entry;
    }
    return true;
}

void* allocate_shadow_near(uintptr_t source, size_t length) {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const uintptr_t granularity = info.dwAllocationGranularity;
    const uintptr_t center = source & ~(granularity - 1);
    constexpr uintptr_t max_distance = uintptr_t{0x7fff0000};
    for (uintptr_t distance = granularity; distance <= max_distance;
         distance += granularity) {
        for (int direction : {1, -1}) {
            uintptr_t candidate = 0;
            if (direction > 0) {
                if (center > (std::numeric_limits<uintptr_t>::max)() - distance)
                    continue;
                candidate = center + distance;
            } else {
                if (center < distance) continue;
                candidate = center - distance;
            }
            void* allocation = VirtualAlloc(reinterpret_cast<void*>(candidate), length,
                MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!allocation) continue;
            return allocation;
        }
    }
    return VirtualAlloc(nullptr, length, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

uint64_t publish_guest_code_locked(Mapping*& mapping,
                                   std::unique_lock<std::mutex>& mapping_lock,
                                   uintptr_t start, size_t length,
                                   size_t instruction_length, bool require_executable,
                                   bool apply_final_protection, DWORD final_protection) {
    if (!mapping->executable || !length || !instruction_length ||
        instruction_length > length ||
        (require_executable &&
            (!guest_range_is_publishable(*mapping, start, length) ||
             !currently_readable(start, length))))
        return fail(13), 0;

    constexpr size_t max_publication_size = 16 * 1024 * 1024;
    if (length > max_publication_size)
        return fail(7), 0;
    const uint64_t displacement = static_cast<uint64_t>(start - mapping->region.start);
    if (mapping->jit_backing_offset >
            (std::numeric_limits<uint64_t>::max)() - displacement ||
        length > (std::numeric_limits<uint64_t>::max)() -
            (mapping->jit_backing_offset + displacement))
        return fail(75), 0;
    const uint64_t backing_start = mapping->jit_backing_offset + displacement;
    // Source bytes are never rewritten, so every generation must be translated
    // from its complete source instruction prefix.
    const size_t previously_translated_prefix = 0;

    if (!currently_readable(start, length)) return fail(13), 0;

    // Remove host execution from every source alias before snapshotting. A
    // producer's guest PROT_EXEC permission is represented by Mapping metadata;
    // host execution is reserved for the immutable translated shadow.
    if (mapping->jit_backing_object &&
        !seal_object_writable_aliases(mapping->jit_backing_object, backing_start, length))
        return fail(13), 0;
    struct SealedAliasesTransaction {
        uint64_t object_id;
        bool committed = false;
        ~SealedAliasesTransaction() {
            if (object_id && !committed)
                (void)restore_object_writable_aliases(object_id);
        }
    } sealed_aliases{mapping->jit_backing_object};
    MEMORY_BASIC_INFORMATION source_info{};
    if (!VirtualQuery(reinterpret_cast<void*>(start), &source_info, sizeof(source_info)) ||
        source_info.State != MEM_COMMIT)
        return fail(13), 0;
    const DWORD source_protection = readonly_protection(source_info.Protect);
    DWORD ignored_source_protection = 0;
    if (source_protection != source_info.Protect &&
        !VirtualProtect(reinterpret_cast<void*>(start), length, source_protection,
                        &ignored_source_protection))
        return fail(memory_error(GetLastError())), 0;

    uint64_t publication_generation = 0;
    if (mapping->jit_backing_object) {
        const auto mapping_key = mapping->region.start;
        const auto expected_base = mapping->base;
        const auto expected_length = mapping->length;
        const auto expected_object = mapping->jit_backing_object;
        const auto expected_backing = mapping->jit_backing_offset;
        publication_generation = advance_object_generation_for_range(
            expected_object, backing_start, length, mapping_lock);
        if (!publication_generation) return 0;
        const auto current = mappings.find(mapping_key);
        if (current == mappings.end() || current->second.base != expected_base ||
            current->second.length != expected_length ||
            current->second.jit_backing_object != expected_object ||
            current->second.jit_backing_offset != expected_backing ||
            start < current->second.region.start ||
            start - current->second.region.start > current->second.length ||
            length > current->second.length - (start - current->second.region.start))
            return fail(11), 0;
        mapping = &current->second;
    } else {
        mapping->jit_published = false;
        bump_exec_generation(*mapping);
        publication_generation = mapping->exec_generation;
    }

    std::vector<unsigned char> original;
    try {
        original.resize(length);
    } catch (const std::bad_alloc&) {
        return fail(12), 0;
    }
    std::memcpy(original.data(), reinterpret_cast<const void*>(start), length);

    std::shared_ptr<ShadowCode> shadow;
    try {
        shadow = std::make_shared<ShadowCode>();
        shadow->source_bytes = original;
    } catch (const std::bad_alloc&) {
        return fail(12), 0;
    }
    if (instruction_length > (SIZE_MAX - length) / 2) return fail(75), 0;
    // Short Jcc instructions may expand from two bytes to six when earlier
    // shadow instructions move their targets outside rel8. Reserving two
    // extra bytes per translated source byte also covers segment-thunk growth.
    const size_t shadow_capacity = length + instruction_length * 2;
    shadow->address = allocate_shadow_near(start, shadow_capacity);
    if (!shadow->address) return fail(memory_error(GetLastError())), 0;
    shadow->length = shadow_capacity;
    auto* shadow_code = static_cast<unsigned char*>(shadow->address);
    std::memcpy(shadow_code, original.data(), length);

    DynamicTranslationContext translation_context{
        start + previously_translated_prefix,
        instruction_length - (std::min)(instruction_length, previously_translated_prefix),
        mapping->jit_backing_object, backing_start + previously_translated_prefix,
        reinterpret_cast<uintptr_t>(shadow_code) + previously_translated_prefix,
        {}, {}, {}, {}, shadow_capacity};

    const auto rollback = [&](int error) -> uint64_t {
        retire_dynamic_syscall_traps(translation_context.syscall_sites);
        retire_dynamic_control_flow_traps(translation_context.control_flow_sites);
        if (mapping->jit_backing_object &&
            !restore_object_writable_aliases(mapping->jit_backing_object))
            return fail(13), 0;
        return fail(error), 0;
    };

    size_t translated_instruction_length =
        translation_context.instruction_length;
    if (translation_context.instruction_length &&
        !translate_guest_code_locked(translation_context.start,
            translation_context.instruction_length,
            reinterpret_cast<void*>(translation_context.shadow_start),
            shadow_capacity, translated_instruction_length,
            translation_context)) {
        const int translation_error = errno ? errno : 95;
        return rollback(translation_error);
    }
    const size_t suffix_length = length - instruction_length;
    if (translated_instruction_length > SIZE_MAX - suffix_length ||
        translated_instruction_length + suffix_length > shadow_capacity)
        return rollback(95);
    const size_t shadow_length = translated_instruction_length + suffix_length;
    if (suffix_length)
        std::memcpy(shadow_code + translated_instruction_length,
            original.data() + instruction_length, suffix_length);
    shadow->length = shadow_length;
    DWORD shadow_protection = 0;
    if (!VirtualProtect(shadow->address, shadow_length, PAGE_EXECUTE_READ, &shadow_protection))
        return rollback(memory_error(GetLastError()));
    if (!FlushInstructionCache(GetCurrentProcess(), shadow->address, shadow_length))
        return rollback(memory_error(GetLastError()));

    // Arm teardown before registration: registration can fail after the
    // translator staged thunk metadata owned by this allocation.
    shadow->registered_length = translated_instruction_length;
    if (winand_register_guest_shadow_range_mapped(shadow->address,
            translated_instruction_length, start, instruction_length,
            mapping->jit_backing_object,
            mapping->jit_backing_object ? backing_start : 0,
            mapping->jit_backing_object ? publication_generation : 0,
            translation_context.pc_map.data(), translation_context.pc_map.size()) != 0)
        return rollback(12);
    shadow->source_instruction_length = instruction_length;
    shadow->source_guest_begin = start;
    shadow->source_backing_begin = backing_start;
    shadow->pc_map = std::move(translation_context.pc_map);
    shadow->instruction_entries = std::move(translation_context.instruction_entries);
    if (apply_final_protection) {
        DWORD ignored = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(start), length,
                            readonly_protection(final_protection), &ignored))
            return rollback(memory_error(GetLastError()));
    }

    if (mapping->jit_backing_object) {
        const auto published_ranges = published_code_ranges.find(
            mapping->jit_backing_object);
        if (published_ranges == published_code_ranges.end()) return rollback(22);
        try {
            if (!insert_published_code_range(published_ranges->second,
                {backing_start, backing_start + length, publication_generation,
                 backing_start, backing_start + (std::max)(instruction_length,
                     previously_translated_prefix), shadow}))
                return rollback(22);
        } catch (const std::bad_alloc&) {
            return rollback(12);
        }
        if (!winand_activate_guest_shadow_range(shadow->address,
                translated_instruction_length)) {
            erase_published_code_ranges_for_shadow(published_ranges->second, shadow);
            return rollback(22);
        }
        for (auto& [base, alias] : mappings) {
            (void)base;
            if (alias.jit_backing_object == mapping->jit_backing_object)
                alias.jit_published = true;
        }
        commit_dynamic_syscall_traps(translation_context, publication_generation);
        commit_dynamic_control_flow_traps(translation_context, publication_generation);
        shadow->syscall_sites = std::move(translation_context.syscall_sites);
        shadow->control_flow_sites = std::move(translation_context.control_flow_sites);
        sealed_aliases.committed = true;
        return publication_generation;
    }
    mapping->jit_published = true;
    if (!winand_activate_guest_shadow_range(shadow->address,
            translated_instruction_length)) {
        mapping->jit_published = false;
        return rollback(22);
    }
    commit_dynamic_syscall_traps(translation_context, publication_generation);
    commit_dynamic_control_flow_traps(translation_context, publication_generation);
    shadow->syscall_sites = std::move(translation_context.syscall_sites);
    shadow->control_flow_sites = std::move(translation_context.control_flow_sites);
    sealed_aliases.committed = true;
    return publication_generation;
}

} // namespace

extern "C" BIONIC_API int winand_guest_jit_record_syscall_site(size_t instruction_offset) {
    auto* context = active_translation_context;
    if (!context || instruction_offset > context->instruction_length ||
        context->instruction_length - instruction_offset < 2 ||
        instruction_offset > (std::numeric_limits<uint64_t>::max)() - context->backing_start ||
        !context->object_id ||
        !std::binary_search(context->instruction_entries.begin(),
            context->instruction_entries.end(), instruction_offset))
        return fail(22);
    size_t shadow_offset = 0;
    size_t translated_end = 0;
    for (const auto& entry : context->pc_map) {
        if (!entry.shadow_length || entry.shadow_offset > SIZE_MAX - entry.shadow_length)
            return fail(22);
        translated_end = (std::max)(translated_end, entry.shadow_offset + entry.shadow_length);
    }
    if (translated_end > context->shadow_capacity ||
        !map_guest_offset_to_shadow(context->pc_map, instruction_offset, shadow_offset) ||
        shadow_offset > translated_end || translated_end - shadow_offset < 2 ||
        context->shadow_start == (std::numeric_limits<uintptr_t>::max)() ||
        shadow_offset > (std::numeric_limits<uintptr_t>::max)() -
            context->shadow_start - 1)
        return fail(22);
    const auto* source = reinterpret_cast<const unsigned char*>(context->start) + instruction_offset;
    const auto* shadow = reinterpret_cast<const unsigned char*>(context->shadow_start) + shadow_offset;
    // A registration is only valid when the original instruction really is
    // Linux SYSCALL and its published shadow contains the UD2 gateway trap.
    // This prevents a producer from registering an arbitrary instruction
    // while leaving a host-executable syscall in the shadow.
    if (source[0] != 0x0f || source[1] != 0x05 ||
        shadow[0] != 0x0f || shadow[1] != 0x0b)
        return fail(22);
    if (!ensure_dynamic_syscall_handler()) return fail(5);
    const uintptr_t shadow_site = context->shadow_start + shadow_offset;
    const uint64_t backing_site = context->backing_start + instruction_offset;
    const size_t old_site_count = context->syscall_sites.size();
    try {
        context->syscall_sites.reserve(old_site_count + 1);
        const std::lock_guard lock(dynamic_syscall_traps_mutex);
        const auto [entry, inserted] = dynamic_syscall_traps.emplace(
            shadow_site, DynamicSyscallTrap{context->object_id, backing_site, 0});
        (void)entry;
        if (!inserted) {
            for (size_t index = old_site_count;
                 index < context->syscall_sites.size(); ++index)
                dynamic_syscall_traps.erase(context->syscall_sites[index]);
            context->syscall_sites.resize(old_site_count);
            return fail(22);
        }
        context->syscall_sites.push_back(shadow_site);
    } catch (const std::bad_alloc&) {
        const std::lock_guard lock(dynamic_syscall_traps_mutex);
        for (size_t index = old_site_count; index < context->syscall_sites.size(); ++index)
            dynamic_syscall_traps.erase(context->syscall_sites[index]);
        context->syscall_sites.resize(old_site_count);
        return fail(12);
    }
    return 0;
}

extern "C" BIONIC_API int winand_guest_jit_record_control_flow_site(
        size_t instruction_offset, size_t shadow_offset,
        size_t instruction_length, uint8_t control_flow_kind) {
    auto* context = active_translation_context;
    constexpr uint8_t kCall = 1;
    constexpr uint8_t kIndirectJump = 2;
    constexpr uint8_t kReturn = 3;
    constexpr uint8_t kDirectJump = 4;
    constexpr uint8_t kConditionalBranch = 5;
    constexpr uint8_t kLoopBranch = 6;
    if (!context || !context->object_id ||
        (control_flow_kind != kCall && control_flow_kind != kIndirectJump &&
         control_flow_kind != kReturn && control_flow_kind != kDirectJump &&
         control_flow_kind != kConditionalBranch && control_flow_kind != kLoopBranch) ||
        !instruction_length || instruction_length > 15 ||
        instruction_offset >= context->instruction_length ||
        instruction_length > context->instruction_length - instruction_offset ||
        instruction_offset > UINT64_MAX - context->backing_start ||
        !std::binary_search(context->instruction_entries.begin(),
            context->instruction_entries.end(), instruction_offset) ||
        !guest_control_flow_dispatcher.load(std::memory_order_acquire) ||
        !ensure_dynamic_control_flow_handler())
        return fail(22);

    size_t mapped_offset = 0;
    if (!map_guest_offset_to_shadow(context->pc_map, instruction_offset, mapped_offset) ||
        mapped_offset != shadow_offset || shadow_offset > context->shadow_capacity ||
        context->shadow_capacity - shadow_offset < 2 ||
        context->shadow_start == UINTPTR_MAX ||
        shadow_offset > UINTPTR_MAX - context->shadow_start - 1)
        return fail(22);
    const auto* shadow = reinterpret_cast<const unsigned char*>(context->shadow_start) +
        shadow_offset;
    if (shadow[0] != 0x0f || shadow[1] != 0x0b) return fail(22);

    const uintptr_t shadow_site = context->shadow_start + shadow_offset;
    const uint64_t backing_site = context->backing_start + instruction_offset;
    const size_t old_site_count = context->control_flow_sites.size();
    try {
        context->control_flow_sites.reserve(old_site_count + 1);
        const std::lock_guard trap_lock(dynamic_control_flow_traps_mutex);
        const auto [found, inserted] = dynamic_control_flow_traps.emplace(
            shadow_site, DynamicControlFlowTrap{context->object_id,
                backing_site, 0, instruction_offset, instruction_length,
                control_flow_kind});
        (void)found;
        if (!inserted) return fail(22);
        context->control_flow_sites.push_back(shadow_site);
    } catch (const std::bad_alloc&) {
        const std::lock_guard trap_lock(dynamic_control_flow_traps_mutex);
        for (size_t index = old_site_count;
             index < context->control_flow_sites.size(); ++index)
            dynamic_control_flow_traps.erase(context->control_flow_sites[index]);
        context->control_flow_sites.resize(old_site_count);
        return fail(12);
    }
    return 0;
}

extern "C" BIONIC_API int winand_guest_jit_record_shadow_thunk_range(
        const void* begin, size_t size, uintptr_t guest_pc,
        const void* owner_shadow_begin) {
    const auto* context = active_translation_context;
    if (!context) return 1;
    const auto thunk_begin = reinterpret_cast<uintptr_t>(begin);
    const auto owner_begin = reinterpret_cast<uintptr_t>(owner_shadow_begin);
    if (!thunk_begin || !size || size > UINTPTR_MAX - thunk_begin || !owner_begin ||
        guest_pc < context->start || guest_pc - context->start >= context->instruction_length ||
        context->shadow_start != owner_begin)
        return fail(22);
    size_t expected_shadow_offset = 0;
    if (!map_guest_offset_to_shadow(context->pc_map,
            static_cast<size_t>(guest_pc - context->start), expected_shadow_offset))
        return fail(22);
    (void)expected_shadow_offset;
    return winand_register_guest_shadow_thunk_range(
        begin, size, guest_pc, owner_shadow_begin);
}

extern "C" BIONIC_API int winand_guest_jit_record_shadow_pc_map(
        const winand_guest_pc_map_entry* entries, size_t entry_count) {
    auto* context = active_translation_context;
    if (!context) return 1;
    if (!entries || !entry_count || !context->pc_map.empty() ||
        entry_count > context->instruction_length)
        return fail(22);
    try {
        context->pc_map.assign(entries, entries + entry_count);
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

extern "C" BIONIC_API int winand_guest_jit_record_instruction_entries(
        const size_t* offsets, size_t entry_count) {
    auto* context = active_translation_context;
    if (!context) return 1;
    if (!offsets || !entry_count || !context->instruction_entries.empty() ||
        entry_count > context->instruction_length || offsets[0] != 0)
        return fail(22);
    size_t previous = 0;
    for (size_t index = 0; index < entry_count; ++index) {
        if (offsets[index] >= context->instruction_length ||
            (index && offsets[index] <= previous))
            return fail(22);
        previous = offsets[index];
    }
    try {
        context->instruction_entries.assign(offsets, offsets + entry_count);
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

extern "C" BIONIC_API void winand_guest_jit_set_translator(GuestJitTranslator translator) {
    guest_jit_translator.store(translator, std::memory_order_release);
}

extern "C" BIONIC_API void winand_guest_jit_set_control_flow_dispatcher(
        winand_guest_control_flow_dispatcher dispatcher) {
    guest_control_flow_dispatcher.store(dispatcher, std::memory_order_release);
    if (dispatcher) (void)ensure_dynamic_control_flow_handler();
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
    std::unique_lock lock(mapping_mutex);
    const auto start = reinterpret_cast<uintptr_t>(code);
    auto* mapping = code ? mapping_for_code_range_locked(start, length) : nullptr;
    if (!mapping) return fail(22), 0;
    const auto displacement = static_cast<uint64_t>(start - mapping->region.start);
    if (mapping->executable && mapping->jit_published &&
        guest_range_is_publishable(*mapping, start, length) &&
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
        mapping, lock, start, length, instruction_length, true, true,
        page_protection(PROT_READ | PROT_EXEC, mapping->copy));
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

extern "C" BIONIC_API uint64_t winand_guest_jit_invalidate(void* code, size_t length) {
    std::unique_lock lock(mapping_mutex);
    const auto start = reinterpret_cast<uintptr_t>(code);
    auto* source = code ? mapping_for_code_range_locked(start, length) : nullptr;
    if (!source) return 0;
    if (!source->jit_backing_object) {
        if (!source->executable) return 0;
        bump_exec_generation(*source);
        source->jit_published = false;
        return source->exec_generation;
    }

    const auto mapping_key = source->region.start;
    auto entry = mappings.find(mapping_key);
    if (entry == mappings.end() || &entry->second != source)
        return fail(11), 0;
    return retire_mapping_code_range(entry, mapping_key, start, length, lock);
}

// Called from the first-chance exception path before SIGSEGV delivery. A write
// fault on a WUGE-sealed alias withdraws every translation covering that
// backing page, opens the aliases for the guest write, and resumes the original
// instruction. Existing leases keep their immutable shadows alive until return.
extern "C" BIONIC_API bool winand_guest_jit_handle_write_fault(const void* address) {
    if (!address) return false;
    const auto start = reinterpret_cast<uintptr_t>(address);
    std::unique_lock lock(mapping_mutex);
    const uintptr_t page_size = system_info().dwPageSize;
    if (!page_size || (page_size & (page_size - 1))) return false;
    const uintptr_t page_start = start & ~(page_size - 1);

    for (;;) {
        auto* mapping = mapping_for_code_range_locked(start, 1);
        if (!mapping || !mapping->jit_backing_object) return false;
        const auto object_id = mapping->jit_backing_object;
        const auto sealed = std::ranges::find_if(mapping->sealed_write_ranges,
            [start](const SealedProtection& range) {
                const auto begin = reinterpret_cast<uintptr_t>(range.address);
                return start >= begin && start - begin < range.length;
            });
        if (sealed == mapping->sealed_write_ranges.end()) {
            MEMORY_BASIC_INFORMATION info{};
            return ::VirtualQuery(address, &info, sizeof(info)) == sizeof(info) &&
                info.State == MEM_COMMIT && protection_is_writable(info.Protect);
        }

        auto gate = execution_gate_locked(object_id);
        if (!gate) return false;
        if (gate->is_closed()) {
            // A concurrent invalidator has closed admission and is waiting
            // for existing leases. A host-side writer has no guest lease to
            // retire on that gate, so wait for the retirement transaction to
            // finish instead of pretending the still-published page is safe
            // to reopen. Revalidate the mapping after dropping the registry
            // lock because it may have been unmapped while we waited.
            lock.unlock();
            gate->wait_until_open();
            lock.lock();
            continue;
        }

        uint64_t backing_start = 0;
        if (!mapping_backing_range(*mapping, page_start, page_size, backing_start))
            return false;
        if (!advance_object_generation_for_range(
                object_id, backing_start, page_size, lock, false))
            return false;
        if (!restore_object_writable_aliases(object_id)) return false;
        MEMORY_BASIC_INFORMATION info{};
        return ::VirtualQuery(address, &info, sizeof(info)) == sizeof(info) &&
            info.State == MEM_COMMIT && protection_is_writable(info.Protect);
    }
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
        !mapping->jit_published ||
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
    const auto ranges = published_code_ranges.find(mapping->jit_backing_object);
    if (ranges == published_code_ranges.end()) return fail(22);
    const auto after = ranges->second.upper_bound(backing_offset);
    if (after == ranges->second.begin()) return fail(22);
    const auto& published = std::prev(after)->second;
    if (backing_offset < published.begin || backing_offset > published.end ||
        length > published.end - backing_offset || !published.shadow ||
        backing_offset < published.translated_begin ||
        backing_offset >= published.translated_end ||
        length > published.translated_end - backing_offset)
        return fail(22);
    size_t translated_entry_offset = 0;
    if (!map_backing_offset_to_shadow(*published.shadow, backing_offset,
            translated_entry_offset) ||
        translated_entry_offset >= published.shadow->length)
        return fail(22);
    uint64_t gate_generation = 0;
    if (!gate->acquire(gate_generation)) return fail(11);
    std::unique_ptr<ActiveCodeExecution> active(new (std::nothrow)
        ActiveCodeExecution(gate, start, length, published.shadow,
            mapping->jit_backing_object, backing_offset, range_generation,
            gate_generation));
    if (!active) {
        gate->release();
        return fail(12);
    }

    active->active = true;
    lease->opaque = active.release();
    return 0;
}

extern "C" BIONIC_API int winand_guest_jit_acquire_guest_entry(
    const void* guest_entry, winand_guest_code_identity* identity,
    winand_guest_code_lease* lease) {
    if (identity) *identity = {};
    if (!guest_entry || !identity || !lease) return fail(22);
    if (lease->opaque) return fail(16);

    const auto start = reinterpret_cast<uintptr_t>(guest_entry);
    std::unique_lock lock(mapping_mutex);
    for (;;) {
    const auto* mapping = mapping_for_code_range_locked(start, 1);
    uint64_t object_id = 0;
    uint64_t backing_offset = 0;
    uint64_t range_limit = 0;
    if (mapping && mapping->executable && mapping->exec_generation &&
        mapping->jit_published && mapping->jit_backing_object) {
        const auto displacement = static_cast<uint64_t>(start - mapping->region.start);
        if (mapping->jit_backing_offset >
            (std::numeric_limits<uint64_t>::max)() - displacement)
            return fail(75);
        object_id = mapping->jit_backing_object;
        backing_offset = mapping->jit_backing_offset + displacement;
        range_limit = static_cast<uint64_t>(mapping->length) - displacement;
    } else {
        auto code = static_guest_code_ranges.upper_bound(start);
        if (code == static_guest_code_ranges.begin()) return fail(22);
        --code;
        const auto& registered = code->second;
        if (start < registered.range->begin || start >= registered.range->end)
            return fail(22);
        const auto image = loaded_images.find(registered.image_base);
        if (image == loaded_images.end()) return fail(22);
        object_id = image->second.object_id;
        const auto displacement = static_cast<uint64_t>(start - registered.range->begin);
        if (registered.range->backing_begin > UINT64_MAX - displacement) return fail(75);
        backing_offset = registered.range->backing_begin + displacement;
        range_limit = static_cast<uint64_t>(registered.range->end - start);
    }

    const auto ranges = published_code_ranges.find(object_id);
    if (ranges == published_code_ranges.end()) return fail(22);
    const auto after = ranges->second.upper_bound(backing_offset);
    if (after == ranges->second.begin()) return fail(22);
    const auto& published = std::prev(after)->second;
    if (backing_offset < published.begin || backing_offset >= published.end ||
        backing_offset < published.translated_begin ||
        backing_offset >= published.translated_end || !published.shadow)
        return fail(22);

    const uint64_t translated_remaining = published.translated_end - backing_offset;
    const uint64_t lease_length64 = (std::min)(range_limit, translated_remaining);
    if (!lease_length64 || lease_length64 > SIZE_MAX) return fail(75);
    const size_t lease_length = static_cast<size_t>(lease_length64);
    const auto range_generation = object_range_generation(
        object_id, backing_offset, lease_length);
    if (!range_generation || range_generation != published.generation)
        return fail(11);

    if (backing_offset < published.shadow->source_backing_begin ||
        backing_offset - published.shadow->source_backing_begin > SIZE_MAX ||
        !std::binary_search(published.shadow->instruction_entries.begin(),
            published.shadow->instruction_entries.end(),
            static_cast<size_t>(backing_offset - published.shadow->source_backing_begin)))
        return fail(22);

    auto gate = execution_gate_locked(object_id);
    if (!gate) return fail(12);
    uint64_t gate_generation = 0;
    ActiveCodeExecution* nested_parent = nullptr;
    if (!gate->acquire(gate_generation)) {
        const auto* const parent = active_guest_code_execution;
        const bool parent_matches = parent && parent->entered &&
            parent->source_object_id == object_id &&
            parent->source_generation == range_generation && parent->gate == gate;
        if (parent_matches &&
            gate->acquire_nested(parent->gate_generation, gate_generation)) {
            // Continue below under the active generation's existing lease.
            nested_parent = const_cast<ActiveCodeExecution*>(parent);
        } else if (gate->is_closed()) {
            lock.unlock();
            gate->wait_until_open();
            lock.lock();
            continue;
        } else {
            return fail(11);
        }
    }
    std::unique_ptr<ActiveCodeExecution> active(new (std::nothrow)
        ActiveCodeExecution(gate, start, lease_length, published.shadow,
            object_id, backing_offset, range_generation,
            gate_generation));
    if (!active) {
        gate->release();
        return fail(12);
    }

    active->active = true;
    active->nested_generation_parent = nested_parent;
    identity->object_id = object_id;
    identity->backing_offset = backing_offset;
    identity->object_generation = range_generation;
    lease->opaque = active.release();
    return 0;
    }
}

extern "C" BIONIC_API void winand_guest_jit_release(winand_guest_code_lease* lease) {
    if (!lease || !lease->opaque) return;
    auto* active = static_cast<ActiveCodeExecution*>(lease->opaque);
    if (active->guest_root_returned) {
        if (active->owner_thread != ::GetCurrentThreadId() ||
            active_guest_code_execution != active->previous_active)
            return;
        lease->opaque = nullptr;
        delete active;
        return;
    }
    if (active->entered &&
        (active->owner_thread != ::GetCurrentThreadId() ||
         active_guest_code_execution != active))
        return;
    if (active->entered) active_guest_code_execution = active->previous_active;
    lease->opaque = nullptr;
    delete active;
}

extern "C" BIONIC_API void* winand_guest_jit_lease_entry(
        const winand_guest_code_lease* lease, const void* guest_entry) {
    if (!lease || !lease->opaque || !guest_entry) return nullptr;
    auto* active = static_cast<ActiveCodeExecution*>(lease->opaque);
    if (active->owner_thread != ::GetCurrentThreadId()) return nullptr;
    const auto entry = reinterpret_cast<uintptr_t>(guest_entry);
    if (entry < active->guest_begin || entry - active->guest_begin >= active->length)
        return nullptr;
    if (active->entered && active_guest_code_execution != active) return nullptr;
    if (entry - active->guest_begin > UINT64_MAX - active->source_backing_offset)
        return nullptr;
    const uint64_t source_offset = active->source_backing_offset +
        (entry - active->guest_begin);
    if (source_offset < active->shadow->source_backing_begin ||
        source_offset - active->shadow->source_backing_begin > SIZE_MAX ||
        !std::binary_search(active->shadow->instruction_entries.begin(),
            active->shadow->instruction_entries.end(),
            static_cast<size_t>(source_offset - active->shadow->source_backing_begin)))
        return nullptr;
    size_t translated_entry_offset = 0;
    if (!map_backing_offset_to_shadow(*active->shadow,
            source_offset,
            translated_entry_offset) ||
        translated_entry_offset >= active->shadow->length)
        return nullptr;
    if (!active->entered) {
        if (active->nested_generation_parent) {
            auto* const parent = active->nested_generation_parent;
            if (!parent->entered || parent != active_guest_code_execution ||
                parent->gate != active->gate ||
                parent->gate_generation != active->gate_generation ||
                parent->source_generation != active->source_generation)
                return nullptr;
        } else if (!active->gate->admit_entry(active->gate_generation)) {
            return nullptr;
        }
        active->previous_active = active_guest_code_execution;
        active_guest_code_execution = active;
        active->entered = true;
    }
    return static_cast<unsigned char*>(active->shadow->address) +
        translated_entry_offset;
}

int bionic::register_guest_dynamic_import(const void* address) noexcept {
    const auto* active = active_guest_code_execution;
    if (!active || !active->entered) return 0;

    const void* image_base = nullptr;
    {
        std::lock_guard lock(mapping_mutex);
        const auto next = static_guest_code_ranges.upper_bound(active->guest_begin);
        if (next == static_guest_code_ranges.begin()) return 0;
        const auto& owner = std::prev(next)->second;
        if (active->guest_begin >= owner.range->end) return 0;
        const auto image = loaded_images.find(owner.image_base);
        if (image == loaded_images.end() ||
            image->second.object_id != active->source_object_id)
            return 0;
        image_base = owner.image_base;
    }
    // The active generation pins the caller. Do not hold the mapping lock
    // while the import registry checks the target's mapping and ELF owner.
    return winand_register_guest_host_function(image_base, address);
}

extern "C" BIONIC_API void* winand_guest_jit_call_begin(const void* guest_entry) {
    if (!guest_entry) {
        errno = EINVAL;
        return nullptr;
    }

    auto* execution = new (std::nothrow) GuestCallExecution{};
    if (!execution) {
        errno = ENOMEM;
        return nullptr;
    }

    const auto guest_address = reinterpret_cast<uintptr_t>(guest_entry);
    if (winand_is_guest_host_function(guest_address)) {
        HMODULE native_module = nullptr;
        if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(guest_entry), &native_module)) {
            delete execution;
            errno = ENOENT;
            return nullptr;
        }
        // The import may have been unregistered while its module was being
        // pinned. Recheck the exact registration after acquiring the module
        // reference; otherwise an address reused by a newly loaded image
        // could be mistaken for the old import.
        if (!winand_is_guest_host_function(guest_address)) {
            ::FreeLibrary(native_module);
            delete execution;
            errno = EACCES;
            return nullptr;
        }
        execution->owner_thread = ::GetCurrentThreadId();
        execution->native_module = native_module;
        execution->native_host = true;
        execution->previous = active_guest_call_execution;
        active_guest_call_execution = execution;
        return const_cast<void*>(guest_entry);
    }

    winand_guest_code_identity identity{};
    if (winand_guest_jit_acquire_guest_entry(guest_entry, &identity,
            &execution->lease) != 0) {
        // A static ELF target may have an exact registered symbol range but
        // no published shadow yet. Ask the owning image to publish that range
        // through the same translator, then resolve and lease its generation.
        // Dynamic ranges and unregistered addresses fail closed here.
        if (winand_prepare_guest_image_code(guest_entry) != 0 ||
            winand_guest_jit_acquire_guest_entry(guest_entry, &identity,
                &execution->lease) != 0) {
            delete execution;
            return nullptr;
        }
    }
    auto* shadow_entry = winand_guest_jit_lease_entry(&execution->lease, guest_entry);
    if (!shadow_entry) {
        winand_guest_jit_release(&execution->lease);
        delete execution;
        errno = EACCES;
        return nullptr;
    }

    execution->previous = active_guest_call_execution;
    active_guest_call_execution = execution;
    return shadow_entry;
}

extern "C" BIONIC_API void* winand_guest_jit_guest_call_begin(
        const void* guest_entry, const void* guest_return_pc) {
    auto* const caller = active_guest_code_execution;
    const auto return_pc = reinterpret_cast<uintptr_t>(guest_return_pc);
    if (!caller || !caller->entered || !guest_entry || !return_pc ||
        caller->owner_thread != ::GetCurrentThreadId()) {
        errno = EINVAL;
        return nullptr;
    }
    // Guest CALL targets must resolve to guest code. Native imports are
    // dispatched by the translated CALL gateway, which preserves the guest
    // return continuation while entering the host ABI. Do not create a
    // host-call frame here: that would put a native address on a guest stack.
    if (winand_is_guest_host_function(reinterpret_cast<uintptr_t>(guest_entry))) {
        errno = EACCES;
        return nullptr;
    }

    // The guest return address is part of the guest ABI and remains on the
    // guest stack. Validate it against the currently leased caller before
    // acquiring a callee generation.
    const auto caller_begin = caller->guest_begin;
    if (return_pc < caller_begin || return_pc - caller_begin >= caller->length ||
        return_pc - caller_begin > UINT64_MAX - caller->source_backing_offset)
        return nullptr;
    const auto caller_source_offset = caller->source_backing_offset +
        (return_pc - caller_begin);
    if (caller_source_offset < caller->shadow->source_backing_begin ||
        caller_source_offset - caller->shadow->source_backing_begin > SIZE_MAX ||
        !std::binary_search(caller->shadow->instruction_entries.begin(),
            caller->shadow->instruction_entries.end(),
            static_cast<size_t>(caller_source_offset -
                caller->shadow->source_backing_begin)))
        return nullptr;
    size_t caller_shadow_offset = 0;
    if (!map_backing_offset_to_shadow(*caller->shadow, caller_source_offset,
            caller_shadow_offset) || caller_shadow_offset >= caller->shadow->length)
        return nullptr;

    auto* const shadow_entry = winand_guest_jit_call_begin(guest_entry);
    if (!shadow_entry) return nullptr;
    auto* const execution = active_guest_call_execution;
    if (!execution || execution->previous == nullptr ||
        execution->lease.opaque == nullptr) {
        winand_guest_jit_call_end();
        errno = EFAULT;
        return nullptr;
    }
    execution->guest_return_pc = return_pc;
    execution->guest_call = true;
    return shadow_entry;
}

extern "C" BIONIC_API void* winand_guest_jit_guest_return(
        const void* guest_return_pc) {
    auto* const execution = active_guest_call_execution;
    const auto return_pc = reinterpret_cast<uintptr_t>(guest_return_pc);
    if (!execution || !execution->guest_call || !return_pc ||
        return_pc != execution->guest_return_pc ||
        execution->lease.opaque == nullptr ||
        execution->previous == nullptr) {
        errno = EINVAL;
        return nullptr;
    }
    auto* const callee = static_cast<ActiveCodeExecution*>(execution->lease.opaque);
    auto* const caller = static_cast<ActiveCodeExecution*>(
        execution->previous->lease.opaque);
    if (!callee->entered || !caller || !caller->entered ||
        callee->owner_thread != ::GetCurrentThreadId() ||
        caller->owner_thread != ::GetCurrentThreadId() ||
        active_guest_code_execution != callee ||
        callee->previous_active != caller ||
        return_pc < caller->guest_begin ||
        return_pc - caller->guest_begin >= caller->length ||
        return_pc - caller->guest_begin > UINT64_MAX - caller->source_backing_offset) {
        errno = EACCES;
        return nullptr;
    }

    const auto source_offset = caller->source_backing_offset +
        (return_pc - caller->guest_begin);
    if (source_offset < caller->shadow->source_backing_begin ||
        source_offset - caller->shadow->source_backing_begin > SIZE_MAX ||
        !std::binary_search(caller->shadow->instruction_entries.begin(),
            caller->shadow->instruction_entries.end(),
            static_cast<size_t>(source_offset - caller->shadow->source_backing_begin))) {
        errno = EACCES;
        return nullptr;
    }
    size_t shadow_offset = 0;
    if (!map_backing_offset_to_shadow(*caller->shadow, source_offset,
            shadow_offset) || shadow_offset >= caller->shadow->length) {
        errno = EACCES;
        return nullptr;
    }
    auto* const shadow_return = static_cast<unsigned char*>(caller->shadow->address) +
        shadow_offset;
    winand_guest_jit_call_end();
    return shadow_return;
}

extern "C" BIONIC_API void* winand_guest_jit_guest_host_tail_transfer(
        void* guest_stack_return_slot) {
    auto* const execution = active_guest_call_execution;
    auto* const active = active_guest_code_execution;
    if (!guest_stack_return_slot || !active || !active->entered ||
        !active->shadow || active->owner_thread != ::GetCurrentThreadId()) {
        errno = EINVAL;
        return nullptr;
    }

    uintptr_t stack_return = 0;
    SIZE_T transferred = 0;
    if (!::ReadProcessMemory(::GetCurrentProcess(), guest_stack_return_slot,
            &stack_return, sizeof(stack_return), &transferred) ||
        transferred != sizeof(stack_return)) {
        errno = EFAULT;
        return nullptr;
    }

    // A PLT stub can be reached by an ordinary CALL inside the same shadow.
    // In that case the hardware CALL already placed a native shadow PC on the
    // stack and no generation frame needs to be transferred or retired.
    const auto shadow_begin = reinterpret_cast<uintptr_t>(active->shadow->address);
    if (stack_return >= shadow_begin &&
        stack_return - shadow_begin < active->shadow->length) {
        size_t guest_offset = 0;
        if (!map_shadow_offset_to_guest(active->shadow->pc_map,
                static_cast<size_t>(stack_return - shadow_begin), guest_offset)) {
            errno = EACCES;
            return nullptr;
        }
        if (!std::binary_search(active->shadow->instruction_entries.begin(),
                active->shadow->instruction_entries.end(),
                guest_offset)) {
            errno = EACCES;
            return nullptr;
        }
        return reinterpret_cast<void*>(stack_return);
    }

    // Root entries and other embedding paths can enter a published shadow
    // directly through a lease without creating a GuestCallExecution frame.
    // A PLT stub reached by an ordinary CALL in that same shadow needs no
    // cross-generation transfer: its hardware return address already points
    // into the active immutable shadow, which was validated above. Only the
    // cross-shadow case below requires the nested call-frame bookkeeping.
    if (!execution || !execution->lease.opaque || execution->lease.opaque != active) {
        errno = EINVAL;
        return nullptr;
    }

    // A root ELF initializer can tail-jump directly from its translated
    // shadow into a resolved native import. Its CALL/RET boundary belongs to
    // the host adapter, not to another guest generation, so there is no
    // guest return PC to translate or call frame to retire here. Preserve the
    // host continuation and let the adapter release this root lease after the
    // native function returns. Require a committed executable image address;
    // an arbitrary guest PC or private data pointer must not pass as a host
    // continuation.
    if (!execution->guest_call) {
        MEMORY_BASIC_INFORMATION return_memory{};
        if (!stack_return || !::VirtualQuery(
                reinterpret_cast<const void*>(stack_return), &return_memory,
                sizeof(return_memory)) || return_memory.State != MEM_COMMIT ||
            return_memory.Type != MEM_IMAGE) {
            errno = EACCES;
            return nullptr;
        }
        const DWORD return_protection = return_memory.Protect & 0xff;
        if (return_protection != PAGE_EXECUTE &&
            return_protection != PAGE_EXECUTE_READ &&
            return_protection != PAGE_EXECUTE_READWRITE &&
            return_protection != PAGE_EXECUTE_WRITECOPY) {
            errno = EACCES;
            return nullptr;
        }
        if (winand_is_guest_code_range(stack_return, 1)) {
            errno = EACCES;
            return nullptr;
        }
        return reinterpret_cast<void*>(stack_return);
    }

    if (!execution->previous) {
        errno = EINVAL;
        return nullptr;
    }

    auto* const callee = active;
    auto* const caller = static_cast<ActiveCodeExecution*>(
        execution->previous->lease.opaque);
    if (!callee->entered || !caller || !caller->entered ||
        callee->owner_thread != ::GetCurrentThreadId() ||
        caller->owner_thread != ::GetCurrentThreadId() ||
        active_guest_code_execution != callee ||
        callee->previous_active != caller ||
        execution->guest_return_pc < caller->guest_begin ||
        execution->guest_return_pc - caller->guest_begin >= caller->length ||
        execution->guest_return_pc - caller->guest_begin >
            UINT64_MAX - caller->source_backing_offset) {
        errno = EACCES;
        return nullptr;
    }
    if (stack_return != execution->guest_return_pc) {
        errno = EFAULT;
        return nullptr;
    }

    const auto source_offset = caller->source_backing_offset +
        (execution->guest_return_pc - caller->guest_begin);
    if (source_offset < caller->shadow->source_backing_begin ||
        source_offset - caller->shadow->source_backing_begin > SIZE_MAX ||
        !std::binary_search(caller->shadow->instruction_entries.begin(),
            caller->shadow->instruction_entries.end(),
            static_cast<size_t>(source_offset -
                caller->shadow->source_backing_begin))) {
        errno = EACCES;
        return nullptr;
    }
    size_t shadow_offset = 0;
    if (!map_backing_offset_to_shadow(*caller->shadow, source_offset,
            shadow_offset) || shadow_offset >= caller->shadow->length) {
        errno = EACCES;
        return nullptr;
    }
    auto* const shadow_return = static_cast<unsigned char*>(caller->shadow->address) +
        shadow_offset;
    if (!::WriteProcessMemory(::GetCurrentProcess(), guest_stack_return_slot,
            &shadow_return, sizeof(shadow_return), &transferred) ||
        transferred != sizeof(shadow_return)) {
        errno = EFAULT;
        return nullptr;
    }

    // The native import returns directly into the caller's immutable shadow.
    // Drop the PLT stub's generation and call frame before entering host code;
    // the caller's lease remains active and pins the return continuation.
    winand_guest_jit_call_end();
    return shadow_return;
}

extern "C" BIONIC_API void* winand_guest_jit_guest_tail_transfer(
        const void* guest_entry) {
    auto* const frame = active_guest_call_execution;
    const auto target = reinterpret_cast<uintptr_t>(guest_entry);
    if (!frame || !frame->lease.opaque || !target) {
        errno = EINVAL;
        return nullptr;
    }
    if (winand_is_guest_host_function(target)) {
        errno = EACCES;
        return nullptr;
    }
    auto* const previous_active = static_cast<ActiveCodeExecution*>(
        frame->lease.opaque);
    if (!previous_active->entered ||
        previous_active->owner_thread != ::GetCurrentThreadId() ||
        active_guest_code_execution != previous_active ||
        (frame->guest_call && (!frame->previous ||
            !frame->previous->lease.opaque))) {
        errno = EACCES;
        return nullptr;
    }
    if (frame->guest_call) {
        auto* const caller = static_cast<ActiveCodeExecution*>(
            frame->previous->lease.opaque);
        if (!caller->entered || previous_active->previous_active != caller) {
            errno = EACCES;
            return nullptr;
        }
    }

    winand_guest_code_identity identity{};
    winand_guest_code_lease next_lease{};
    if (winand_guest_jit_acquire_guest_entry(guest_entry, &identity,
            &next_lease) != 0) {
        // Static ELF function entries are translated lazily through their
        // registered image range, using the same WUGE translator and lease
        // registry as dynamic publications.
        if (winand_prepare_guest_image_code(guest_entry) != 0 ||
            winand_guest_jit_acquire_guest_entry(guest_entry, &identity,
                &next_lease) != 0)
            return nullptr;
    }
    auto* const next_entry = winand_guest_jit_lease_entry(
        &next_lease, guest_entry);
    if (!next_entry || !next_lease.opaque) {
        winand_guest_jit_release(&next_lease);
        errno = EACCES;
        return nullptr;
    }

    auto* const next_active = static_cast<ActiveCodeExecution*>(
        next_lease.opaque);
    // lease_entry temporarily nests the new execution under the old one. A
    // tail jump replaces the old frame, so reconnect the new lease to the old
    // frame's caller before releasing the old generation.
    if (!next_active->entered || next_active->previous_active != previous_active ||
        active_guest_code_execution != next_active) {
        winand_guest_jit_release(&next_lease);
        errno = EACCES;
        return nullptr;
    }
    next_active->previous_active = previous_active->previous_active;
    next_active->nested_generation_parent = nullptr;
    frame->lease = next_lease;
    previous_active->gate->release();
    previous_active->active = false;
    previous_active->entered = false;
    delete previous_active;
    return next_entry;
}

extern "C" BIONIC_API void* winand_guest_jit_current_shadow_thunk_entry(
        const void* thunk_entry) {
    auto* const active = active_guest_code_execution;
    const auto target = reinterpret_cast<uintptr_t>(thunk_entry);
    if (!active || !active->entered || !active->shadow || !target ||
        active->owner_thread != ::GetCurrentThreadId() ||
        !winand_is_guest_shadow_thunk_for_owner(target, active->shadow->address)) {
        errno = EACCES;
        return nullptr;
    }
    // The active generation lease pins the owner shadow, and the registry
    // proves that this exact address belongs to one of its published thunks.
    return const_cast<void*>(thunk_entry);
}

extern "C" BIONIC_API void* winand_guest_jit_current_shadow_entry(
        const void* guest_entry) {
    auto* const active = active_guest_code_execution;
    const auto target = reinterpret_cast<uintptr_t>(guest_entry);
    if (!active || !active->entered || !target ||
        active->owner_thread != ::GetCurrentThreadId() ||
        target < active->guest_begin || target - active->guest_begin >= active->length ||
        target - active->guest_begin > UINT64_MAX - active->source_backing_offset) {
        errno = EACCES;
        return nullptr;
    }
    const uint64_t backing_offset = active->source_backing_offset +
        (target - active->guest_begin);
    if (backing_offset < active->shadow->source_backing_begin ||
        backing_offset - active->shadow->source_backing_begin > SIZE_MAX) {
        errno = EACCES;
        return nullptr;
    }
    const size_t source_offset = static_cast<size_t>(
        backing_offset - active->shadow->source_backing_begin);
    if (!std::binary_search(active->shadow->instruction_entries.begin(),
            active->shadow->instruction_entries.end(), source_offset)) {
        errno = EACCES;
        return nullptr;
    }
    size_t shadow_offset = 0;
    if (!map_backing_offset_to_shadow(*active->shadow, backing_offset,
            shadow_offset) || shadow_offset >= active->shadow->length) {
        errno = EACCES;
        return nullptr;
    }
    return static_cast<unsigned char*>(active->shadow->address) + shadow_offset;
}

extern "C" BIONIC_API int winand_guest_jit_guest_root_return(
        const void* host_return_pc) {
    auto* const execution = active_guest_call_execution;
    const auto return_pc = reinterpret_cast<uintptr_t>(host_return_pc);
    if (!return_pc) {
        errno = EINVAL;
        return 0;
    }
    ActiveCodeExecution* active = nullptr;
    if (execution && !execution->guest_call && !execution->guest_root_returned &&
        execution->lease.opaque) {
        active = static_cast<ActiveCodeExecution*>(execution->lease.opaque);
    } else if (!execution || (execution->guest_call &&
            execution->lease.opaque != active_guest_code_execution)) {
        // Explicit PublishedGuestCodeLease users own the lease outside the
        // corresponding dispatcher call frame. Mark that active frame as
        // returned so its host adapter can release it after control returns.
        active = active_guest_code_execution;
    } else {
        errno = EINVAL;
        return 0;
    }
    if (!active || !active->entered ||
        active->owner_thread != ::GetCurrentThreadId() ||
        active_guest_code_execution != active) {
        errno = EACCES;
        return 0;
    }
    uintptr_t ignored_guest_pc = 0;
    if (winand_guest_shadow_location_for_pc(return_pc, &ignored_guest_pc,
            nullptr, nullptr, nullptr, nullptr)) {
        errno = EACCES;
        return 0;
    }
    MEMORY_BASIC_INFORMATION return_region{};
    if (::VirtualQuery(reinterpret_cast<const void*>(return_pc),
            &return_region, sizeof(return_region)) != sizeof(return_region) ||
        return_region.State != MEM_COMMIT) {
        errno = EACCES;
        return 0;
    }
    const DWORD return_protection = return_region.Protect & 0xff;
    if (return_protection != PAGE_EXECUTE &&
        return_protection != PAGE_EXECUTE_READ &&
        return_protection != PAGE_EXECUTE_READWRITE &&
        return_protection != PAGE_EXECUTE_WRITECOPY) {
        errno = EACCES;
        return 0;
    }

    // This is the adapter boundary: the host return address remains on the
    // native stack, while subsequent guest-PC attribution returns to the
    // previously active guest frame (if the adapter was nested).
    if (execution) execution->guest_root_returned = true;
    active->guest_root_returned = true;
    active_guest_code_execution = active->previous_active;
    return 1;
}

extern "C" BIONIC_API void winand_guest_jit_call_end(void) {
    auto* execution = active_guest_call_execution;
    if (!execution) return;

    if (execution->native_host) {
        if (execution->owner_thread != ::GetCurrentThreadId()) return;
        active_guest_call_execution = execution->previous;
        if (execution->native_module) ::FreeLibrary(execution->native_module);
        delete execution;
        return;
    }

    auto* active = static_cast<ActiveCodeExecution*>(execution->lease.opaque);
    if (execution->guest_root_returned) {
        if (!active || active->owner_thread != ::GetCurrentThreadId() ||
            active_guest_code_execution != active->previous_active)
            return;
        active_guest_call_execution = execution->previous;
        winand_guest_jit_release(&execution->lease);
        delete execution;
        return;
    }
    if (!active || !active->entered ||
        active->owner_thread != ::GetCurrentThreadId() ||
        active_guest_code_execution != active)
        return;

    active_guest_call_execution = execution->previous;
    winand_guest_jit_release(&execution->lease);
    delete execution;
}

extern "C" BIONIC_API size_t winand_guest_jit_call_depth(void) {
    size_t depth = 0;
    for (auto* execution = active_guest_call_execution; execution;
         execution = execution->previous) {
        if (depth == SIZE_MAX) return SIZE_MAX;
        ++depth;
    }
    return depth;
}

extern "C" BIONIC_API void winand_guest_jit_cleanup_to_depth(size_t depth) {
    size_t current = winand_guest_jit_call_depth();
    while (current > depth) {
        auto* const previous = active_guest_call_execution;
        winand_guest_jit_call_end();
        if (active_guest_call_execution == previous) break;
        --current;
    }
}

extern "C" BIONIC_API void winand_guest_jit_cleanup_thread(void) {
    winand_guest_jit_cleanup_to_depth(0);
}

extern "C" BIONIC_API bool winand_guest_jit_active_shadow_location(
        uintptr_t translated_pc, uintptr_t* guest_pc, uint64_t* source_object_id,
        uint64_t* source_backing_offset, uint64_t* source_generation,
        uintptr_t* translated_offset) {
    const auto* active = active_guest_code_execution;
    if (!active || !active->entered) return false;
    const auto begin = reinterpret_cast<uintptr_t>(active->shadow->address);
    if (translated_pc < begin ||
        translated_pc - begin >= active->shadow->registered_length) return false;
    const auto offset = translated_pc - begin;
    size_t source_offset = 0;
    if (!map_shadow_offset_to_guest(active->shadow->pc_map,
            static_cast<size_t>(offset), source_offset) ||
        source_offset > UINT64_MAX - active->shadow->source_backing_begin)
        return false;
    const uint64_t source_backing = active->shadow->source_backing_begin + source_offset;
    if (source_backing < active->source_backing_offset ||
        source_backing - active->source_backing_offset >= active->length)
        return false;
    if (guest_pc) *guest_pc = active->guest_begin +
        static_cast<uintptr_t>(source_backing - active->source_backing_offset);
    if (source_object_id) *source_object_id = active->source_object_id;
    if (source_backing_offset)
        *source_backing_offset = active->source_object_id ? source_backing : 0;
    if (source_generation) *source_generation = active->source_generation;
    if (translated_offset) *translated_offset = offset;
    return true;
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
