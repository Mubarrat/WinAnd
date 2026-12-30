#include "winand/guest_code_translator.h"

#include "winand/guest_instruction_decoder.h"
#include "winand/guest_segment_base_thunk.h"
#include "elf_unwind_cfi.h"
#include "libc/guest_code_identity.h"
#include "libc/link.h"
#include "libc/sys/mman.h"
#include "libc/tls.h"

#include <Windows.h>

#include <algorithm>
#include <iterator>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace winand::guest {
namespace {

struct ShadowAllocation final {
	void* address = nullptr;
	bool decommit_on_release = false;
	bool preserve_placeholder_on_release = false;
	DWORD error = ERROR_SUCCESS;
};

constexpr DWORD kMemPreservePlaceholder = 0x00000002;
constexpr DWORD kMemReplacePlaceholder = 0x00004000;

using VirtualAlloc2Fn = PVOID (WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG,
	void*, ULONG);

VirtualAlloc2Fn GetVirtualAlloc2() noexcept {
	auto* const kernel_base = ::GetModuleHandleW(L"KernelBase.dll");
	return kernel_base ? reinterpret_cast<VirtualAlloc2Fn>(
		::GetProcAddress(kernel_base, "VirtualAlloc2")) : nullptr;
}

ShadowAllocation AllocateShadowNear(uintptr_t guest_address, size_t size,
									 size_t allocation_granularity) noexcept {
	SYSTEM_INFO info{};
	::GetSystemInfo(&info);
	const auto minimum = reinterpret_cast<uintptr_t>(info.lpMinimumApplicationAddress);
	const auto maximum = reinterpret_cast<uintptr_t>(info.lpMaximumApplicationAddress);
	MEMORY_BASIC_INFORMATION source_region{};
	if (::VirtualQuery(reinterpret_cast<const void*>(guest_address), &source_region,
			sizeof(source_region)) != sizeof(source_region))
		return {nullptr, false, false, ::GetLastError()};
	const auto source_allocation = source_region.AllocationBase;
	const uintptr_t rel32_reach = static_cast<uintptr_t>(INT32_MAX);
	if (size >= rel32_reach) return {nullptr, false, false, ERROR_INVALID_PARAMETER};
	const uintptr_t usable_reach = rel32_reach - size;
	const uintptr_t lower = guest_address > usable_reach
		? (std::max)(minimum, guest_address - usable_reach) : minimum;
	const uintptr_t upper = guest_address <= maximum - usable_reach
		? (std::min)(maximum, guest_address + usable_reach) : maximum;
	const auto virtual_alloc2 = GetVirtualAlloc2();

	auto try_candidate = [&](uintptr_t candidate,
			const MEMORY_BASIC_INFORMATION& region) noexcept -> ShadowAllocation {
		if (region.State == MEM_FREE) {
			if (void* result = ::VirtualAlloc(reinterpret_cast<void*>(candidate), size,
					MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
				return {result, false, false, ERROR_SUCCESS};
			return {nullptr, false, false, ::GetLastError()};
		}
		if (region.State != MEM_RESERVE) return {};
		if (region.AllocationBase == source_allocation) {
			if (void* result = ::VirtualAlloc(reinterpret_cast<void*>(candidate), size,
					MEM_COMMIT, PAGE_READWRITE))
				return {result, true, false, ERROR_SUCCESS};
			return {nullptr, false, false, ::GetLastError()};
		}

		// Prepared bundles reserve a multi-gigabyte placeholder arena and then
		// replace individual image ranges with mapped views. Those views have
		// their own AllocationBase, so comparing a neighbouring placeholder's
		// AllocationBase with the image view incorrectly rejects the free arena
		// space. Split the candidate range from its placeholder and replace that
		// exact range with a private executable-shadow allocation instead.
		if (region.Type != MEM_PRIVATE || !virtual_alloc2) return {};
		if (!::VirtualFree(reinterpret_cast<void*>(candidate), size,
				MEM_RELEASE | kMemPreservePlaceholder))
			return {nullptr, false, false, ::GetLastError()};
		if (void* result = virtual_alloc2(::GetCurrentProcess(),
				reinterpret_cast<void*>(candidate), size,
				MEM_RESERVE | MEM_COMMIT | kMemReplacePlaceholder,
				PAGE_READWRITE, nullptr, 0))
			return {result, false, true, ERROR_SUCCESS};
		return {nullptr, false, false, ::GetLastError()};
	};

	auto scan = [&](bool upward) -> ShadowAllocation {
		uintptr_t cursor = guest_address &
			~(static_cast<uintptr_t>(allocation_granularity) - 1);
		DWORD last_error = ERROR_NOT_ENOUGH_MEMORY;
		for (;;) {
			MEMORY_BASIC_INFORMATION region{};
			if (::VirtualQuery(reinterpret_cast<const void*>(cursor), &region,
					sizeof(region)) != sizeof(region))
				return {nullptr, false, false, ::GetLastError()};
			const uintptr_t region_begin = reinterpret_cast<uintptr_t>(region.BaseAddress);
			if (region.RegionSize > UINTPTR_MAX - region_begin) return {};
			const uintptr_t region_end = region_begin + region.RegionSize;
			if ((region.State == MEM_FREE || region.State == MEM_RESERVE) &&
				region_end > region_begin && region_end - region_begin >= size) {
				uintptr_t candidate = 0;
				if (upward) {
					const uintptr_t start = (std::max)(region_begin, lower);
					if (start <= UINTPTR_MAX - (allocation_granularity - 1))
						candidate = (start + allocation_granularity - 1) &
							~(static_cast<uintptr_t>(allocation_granularity) - 1);
				} else {
					const uintptr_t end = (std::min)(region_end, upper);
					if (end >= size)
						candidate = (end - size) &
							~(static_cast<uintptr_t>(allocation_granularity) - 1);
				}
				if (candidate && candidate >= lower && candidate <= upper &&
					candidate >= region_begin && candidate <= region_end &&
					size <= region_end - candidate) {
					auto result = try_candidate(candidate, region);
					if (result.address) return result;
					if (result.error != ERROR_SUCCESS) last_error = result.error;
				}
			}
			if (upward) {
				if (region_end <= cursor || region_end > upper) break;
				cursor = region_end;
			} else {
				if (region_begin >= cursor || region_begin <= lower) break;
				cursor = region_begin - 1;
			}
		}
		return {nullptr, false, false, last_error};
	};

	if (auto result = scan(true); result.address) return result;
	return scan(false);
}

using ShadowOperation = GuestShadowOperation;

struct ThunkBlock {
    HANDLE section = nullptr;
    uint8_t* writable = nullptr;
    uint8_t* executable = nullptr;
    size_t used = 0;

    ~ThunkBlock() {
        if (writable) ::UnmapViewOfFile(writable);
        if (executable) ::UnmapViewOfFile(executable);
        if (section) ::CloseHandle(section);
    }
};

struct ThunkSlot {
    ThunkBlock* block = nullptr;
    uint8_t* writable = nullptr;
    uint8_t* executable = nullptr;
    uintptr_t owner_shadow = 0;
    size_t reservations = 0;
    std::shared_ptr<std::mutex> writer_mutex;
};

std::mutex thunk_mutex;
std::vector<std::unique_ptr<ThunkBlock>> thunk_blocks;
std::unordered_map<uintptr_t, ThunkSlot> thunk_slots;
std::vector<ThunkSlot> reusable_thunk_slots;
constexpr size_t kThunkBlockSize = 64 * 1024;
constexpr size_t kThunkSlotSize = 256;
constexpr size_t kThunkCapacityBytes = 16 * 1024 * 1024;

bool within_rel32(uintptr_t from_after_instruction, uintptr_t to,
                  int32_t& displacement) noexcept {
    if (to >= from_after_instruction) {
        const auto distance = to - from_after_instruction;
        if (distance > static_cast<uintptr_t>(INT32_MAX)) return false;
        displacement = static_cast<int32_t>(distance);
    } else {
        const auto distance = from_after_instruction - to;
        if (distance > static_cast<uintptr_t>(INT32_MAX) + 1) return false;
        displacement = static_cast<int32_t>(-static_cast<int64_t>(distance));
    }
    return true;
}

std::unique_ptr<ThunkBlock> allocate_thunk_block_near(uintptr_t site) {
    SYSTEM_INFO system_info{};
    ::GetSystemInfo(&system_info);
    const uintptr_t granularity = system_info.dwAllocationGranularity;
    const uintptr_t center = site & ~(granularity - 1);
    auto* section = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr,
        PAGE_EXECUTE_READWRITE, 0, static_cast<DWORD>(kThunkBlockSize), nullptr);
    if (!section) return {};

    void* executable = nullptr;
    // Keep the map search bounded. JIT arenas are large enough that a nearby
    // free view should exist well inside rel32 reach; do not spend startup
    // seconds probing the entire two-gigabyte range on a fragmented process.
    constexpr uintptr_t radius = 0x03ff0000;
    for (uintptr_t distance = granularity; distance <= radius && !executable;
         distance += granularity) {
        if (center <= UINTPTR_MAX - distance)
            executable = ::MapViewOfFileEx(section, FILE_MAP_READ | FILE_MAP_EXECUTE,
                0, 0, kThunkBlockSize, reinterpret_cast<void*>(center + distance));
        if (!executable && center > distance)
            executable = ::MapViewOfFileEx(section, FILE_MAP_READ | FILE_MAP_EXECUTE,
                0, 0, kThunkBlockSize, reinterpret_cast<void*>(center - distance));
    }
    if (!executable) {
        ::CloseHandle(section);
        return {};
    }
    auto* writable = static_cast<uint8_t*>(::MapViewOfFile(
        section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, kThunkBlockSize));
    if (!writable) {
        ::UnmapViewOfFile(executable);
        ::CloseHandle(section);
        return {};
    }
    auto block = std::make_unique<ThunkBlock>();
    block->section = section;
    block->writable = writable;
    block->executable = static_cast<uint8_t*>(executable);
    return block;
}

bool acquire_thunk_slot(uintptr_t site, uintptr_t owner_shadow,
                        ThunkSlot*& result) {
    if (!site || !owner_shadow) return false;
    std::lock_guard lock(thunk_mutex);
    if (const auto found = thunk_slots.find(site); found != thunk_slots.end()) {
        if (found->second.owner_shadow != owner_shadow) {
            if (found->second.reservations ||
                winand_guest_shadow_thunk_registered_for_owner(
                    reinterpret_cast<uintptr_t>(found->second.executable),
                    reinterpret_cast<const void*>(found->second.owner_shadow)))
                return false;
            found->second.owner_shadow = owner_shadow;
        }
        ++found->second.reservations;
        result = &found->second;
        return true;
    }

    // A shadow generation owns its helper slots. Once its metadata is
    // unregistered, the slot can be reused by a later generation. Reclaim
    // lazily at capacity so ordinary publication remains O(1) on the hot path.
    if (reusable_thunk_slots.empty() &&
        thunk_blocks.size() * kThunkBlockSize >= kThunkCapacityBytes) {
        for (auto iterator = thunk_slots.begin(); iterator != thunk_slots.end();) {
            const auto& slot = iterator->second;
            if (!slot.reservations &&
                !winand_guest_shadow_thunk_registered_for_owner(
                    reinterpret_cast<uintptr_t>(slot.executable),
                    reinterpret_cast<const void*>(slot.owner_shadow))) {
                reusable_thunk_slots.push_back(slot);
                iterator = thunk_slots.erase(iterator);
            } else {
                ++iterator;
            }
        }
    }

    ThunkSlot selected_slot{};
    if (!reusable_thunk_slots.empty()) {
        selected_slot = reusable_thunk_slots.back();
        reusable_thunk_slots.pop_back();
        selected_slot.owner_shadow = owner_shadow;
        selected_slot.reservations = 1;
        const auto [entry, inserted] = thunk_slots.emplace(site, selected_slot);
        if (!inserted) {
            reusable_thunk_slots.push_back(selected_slot);
            return false;
        }
        result = &entry->second;
        return true;
    }
    if (thunk_blocks.size() * kThunkBlockSize >= kThunkCapacityBytes) return false;

    ThunkBlock* selected = nullptr;
    for (const auto& block : thunk_blocks) {
        if (block->used + kThunkSlotSize > kThunkBlockSize) continue;
        int32_t ignored = 0;
        const auto exec = reinterpret_cast<uintptr_t>(block->executable + block->used);
        if (within_rel32(site + 5, exec, ignored)) {
            selected = block.get();
            break;
        }
    }
    if (!selected) {
        auto block = allocate_thunk_block_near(site);
        if (!block) return false;
        selected = block.get();
        thunk_blocks.push_back(std::move(block));
    }

    const size_t offset = selected->used;
    selected->used += kThunkSlotSize;
    const auto [entry, inserted] = thunk_slots.emplace(site, ThunkSlot{
        selected, selected->writable + offset, selected->executable + offset,
        owner_shadow, 1, std::make_shared<std::mutex>()});
    if (!inserted) return false;
    result = &entry->second;
    return true;
}

void release_thunk_slot_reservation(uintptr_t site) noexcept {
    std::lock_guard lock(thunk_mutex);
    const auto found = thunk_slots.find(site);
    if (found != thunk_slots.end() && found->second.reservations)
        --found->second.reservations;
}

bool publish_shadow_thunk(const DynamicShadowInstruction& shadow,
                          uintptr_t shadow_base, uintptr_t guest_base,
                          std::vector<uint8_t>& output) {
    if (shadow.shadow_offset > UINTPTR_MAX - shadow_base ||
        shadow.site_offset > UINTPTR_MAX - guest_base)
        return false;
    const uintptr_t site = shadow_base + shadow.shadow_offset;
    ThunkSlot* slot = nullptr;
    if (!acquire_thunk_slot(site, shadow_base, slot)) return false;
    struct SlotReservation final {
        uintptr_t site;
        ~SlotReservation() { release_thunk_slot_reservation(site); }
    } reservation{site};
    if (!slot->writer_mutex) return false;
    std::lock_guard writer_lock(*slot->writer_mutex);
    // The helper resolves GuestThreadState on the executing host thread. A
    // translation worker does not need (and must not be required) to own one.
    const auto helper_address = reinterpret_cast<uintptr_t>(
        &winand_guest_thread_state_current_ms_abi);

    GuestSegmentTranslation translation;
    std::string error;
    if (!EmitGuestSegmentInstruction(shadow, site,
            reinterpret_cast<uintptr_t>(slot->executable), helper_address,
            translation, error))
        return false;
    auto& code = translation.thunk;
    const auto replacement_length = shadow.replacement_length
        ? shadow.replacement_length : shadow.instruction_length;
    if (translation.replacement.size() != replacement_length ||
        code.size() > kThunkSlotSize)
        return false;
    std::memset(slot->writable, 0x90, kThunkSlotSize);
    std::memcpy(slot->writable, code.data(), code.size());
    if (!::FlushInstructionCache(::GetCurrentProcess(), slot->executable, code.size()))
        return false;

    const int metadata_result = winand_guest_jit_record_shadow_thunk_range(
        slot->executable, code.size(), guest_base + shadow.site_offset,
        reinterpret_cast<const void*>(shadow_base));
    if (metadata_result < 0)
        return false;
    // Dynamic publication has an active translation context and records the
    // thunk through that transaction. Static ELF function preparation does
    // not; register the same owner-bound metadata directly so its thunk is
    // visible only for the lifetime of the published static shadow.
    if (metadata_result > 0 && winand_register_guest_shadow_thunk_range(
            slot->executable, code.size(), guest_base + shadow.site_offset,
            reinterpret_cast<const void*>(shadow_base)) != 0)
        return false;
    if (shadow.shadow_offset > output.size() ||
        translation.replacement.size() > output.size() - shadow.shadow_offset)
        return false;
    std::copy(translation.replacement.begin(), translation.replacement.end(),
              output.begin() + static_cast<std::ptrdiff_t>(shadow.shadow_offset));
    return true;
}

// Static ELF shadows are immutable after publication and are commonly carved
// out of the bundle's already-reserved address arena. Mapping a second section
// view near such a shadow fails because the surrounding address range is
// reserved by the arena. Keep each static segment thunk in the unused tail of
// its owning shadow allocation instead. The thunk range is registered
// separately, so guest-PC mapping still covers only translated instructions.
bool publish_static_shadow_thunk(const DynamicShadowInstruction& shadow,
        uintptr_t shadow_base, uintptr_t guest_base,
        size_t translated_code_size, size_t allocation_size,
        std::vector<uint8_t>& output, std::string& error) {
    error.clear();
    const auto replacement_length = shadow.replacement_length
        ? shadow.replacement_length : shadow.instruction_length;
    if (shadow.shadow_offset > translated_code_size ||
        replacement_length > translated_code_size - shadow.shadow_offset ||
        shadow.site_offset > UINTPTR_MAX - guest_base ||
        shadow.shadow_offset > UINTPTR_MAX - shadow_base) {
        error = "segment instruction lies outside the translated shadow";
        return false;
    }

    constexpr size_t alignment = 16;
    if (output.size() > SIZE_MAX - (alignment - 1)) {
        error = "segment thunk alignment overflows";
        return false;
    }
    const size_t thunk_offset = (output.size() + alignment - 1) & ~(alignment - 1);
    if (thunk_offset > allocation_size ||
        winand::guest::kGuestTlsThunkStride > allocation_size - thunk_offset) {
        error = "static shadow allocation has no room for its segment thunk";
        return false;
    }
    if (thunk_offset > UINTPTR_MAX - shadow_base) {
        error = "segment thunk address overflows";
        return false;
    }

    const uintptr_t site = shadow_base + shadow.shadow_offset;
    const uintptr_t thunk_address = shadow_base + thunk_offset;
    const auto helper_address = reinterpret_cast<uintptr_t>(
        &winand_guest_thread_state_current_ms_abi);
    GuestSegmentTranslation translation;
    if (!EmitGuestSegmentInstruction(shadow, site, thunk_address,
            helper_address, translation, error))
        return false;
    if (translation.replacement.size() != replacement_length ||
        translation.thunk.empty() ||
        translation.thunk.size() > winand::guest::kGuestTlsThunkStride ||
        translation.thunk.size() > allocation_size - thunk_offset) {
        error = "emitted segment thunk exceeds its reserved shadow tail";
        return false;
    }

    output.resize(thunk_offset + translation.thunk.size(), 0x90);
    std::copy(translation.thunk.begin(), translation.thunk.end(),
        output.begin() + static_cast<std::ptrdiff_t>(thunk_offset));

    const int metadata_result = winand_guest_jit_record_shadow_thunk_range(
        reinterpret_cast<const void*>(thunk_address), translation.thunk.size(),
        guest_base + shadow.site_offset,
        reinterpret_cast<const void*>(shadow_base));
    if (metadata_result < 0) {
        error = "WUGE rejected segment-thunk metadata";
        return false;
    }
    if (metadata_result > 0 && winand_register_guest_shadow_thunk_range(
            reinterpret_cast<const void*>(thunk_address), translation.thunk.size(),
            guest_base + shadow.site_offset,
            reinterpret_cast<const void*>(shadow_base)) != 0) {
        error = "could not register the owner-bound segment thunk";
        return false;
    }

    if (shadow.shadow_offset > output.size() ||
        translation.replacement.size() > output.size() - shadow.shadow_offset) {
        error = "segment replacement lies outside the translated shadow";
        return false;
    }
    std::copy(translation.replacement.begin(), translation.replacement.end(),
        output.begin() + static_cast<std::ptrdiff_t>(shadow.shadow_offset));
    return true;
}

void ReportTranslationFailure(const char* reason) noexcept {
    static std::atomic<unsigned> reports{0};
    if (reports.fetch_add(1, std::memory_order_relaxed) >= 8) return;
    std::fprintf(stderr, "[WinAnd WUGE] Dynamic code translation failed: %s\n",
                 reason ? reason : "unknown error");
}

bool RelocatePcRelativeReferences(std::vector<uint8_t>& output,
        const std::vector<DecodedInstruction>& instructions,
        const std::vector<GuestPcMapEntry>& pc_map,
        uint64_t guest_base, uint64_t shadow_base) {
    const auto map_target = [&](uint64_t target, uint64_t& mapped) {
        if (target < guest_base || target - guest_base >=
                (pc_map.empty() ? 0 : pc_map.back().guest_offset +
                    pc_map.back().guest_length)) {
            mapped = target;
            return true;
        }
        const auto source_offset = static_cast<size_t>(target - guest_base);
        const auto after = std::ranges::upper_bound(pc_map, source_offset, {},
            &GuestPcMapEntry::guest_offset);
        if (after == pc_map.begin()) return false;
        const auto& entry = *std::prev(after);
        const auto within = source_offset - entry.guest_offset;
        if (within >= entry.guest_length || (!entry.linear && within)) return false;
        const auto mapped_offset = entry.shadow_offset + within;
        if (mapped_offset > UINT64_MAX - shadow_base) return false;
        mapped = shadow_base + mapped_offset;
        return true;
    };
    size_t map_index = 0;
    for (const auto& instruction : instructions) {
        // CALL instructions are replaced by dispatcher traps, which consume
        // their original relative target from the authoritative source bytes.
        // Direct JMP/Jcc instructions are relocated normally when their target
        // stays inside this shadow; only cross-range transfers become traps.
        if (instruction.is_call || instruction.is_loop_branch ||
            (instruction.is_indirect_branch && instruction.is_unconditional_branch))
            continue;
        if (instruction.is_conditional_branch ||
            (instruction.is_unconditional_branch && !instruction.is_indirect_branch)) {
            if (!instruction.direct_control_flow_target ||
                *instruction.direct_control_flow_target < guest_base ||
                *instruction.direct_control_flow_target - guest_base >=
                    (pc_map.empty() ? 0 : pc_map.back().guest_offset +
                        pc_map.back().guest_length))
                continue;
        }
        const auto instruction_offset = instruction.guest_address - guest_base;
        const bool short_jcc = instruction.is_conditional_branch &&
            instruction.has_condition_code && instruction.length == 2 &&
            instruction.bytes[0] >= 0x70 && instruction.bytes[0] <= 0x7f;
        const bool short_jmp = instruction.is_unconditional_branch &&
            !instruction.is_indirect_branch && !instruction.is_call &&
            instruction.length == 2 && instruction.bytes[0] == 0xeb;
        const bool local_short_branch = short_jcc || short_jmp;
        // The decoder emits instructions and map spans in guest order.
        while (map_index < pc_map.size() &&
               instruction_offset >= pc_map[map_index].guest_offset &&
               instruction_offset - pc_map[map_index].guest_offset >=
                   pc_map[map_index].guest_length)
            ++map_index;
        if (map_index == pc_map.size() ||
            instruction_offset < pc_map[map_index].guest_offset) return false;
        const auto* location = &pc_map[map_index];
        const auto output_instruction_offset = location->shadow_offset +
            (location->linear ? instruction_offset - location->guest_offset : 0);
        if (local_short_branch) {
            if (location->linear || instruction.pc_relative_references.size() != 1 ||
                !instruction.direct_control_flow_target ||
                output_instruction_offset > output.size())
                return false;
            uint64_t target = *instruction.direct_control_flow_target;
            if (target < guest_base || target - guest_base >=
                    (pc_map.empty() ? 0 : pc_map.back().guest_offset +
                        pc_map.back().guest_length) ||
                !map_target(target, target))
                return false;
            const size_t expanded_length = short_jcc ? 6 : 5;
            if (expanded_length > output.size() - output_instruction_offset ||
                output_instruction_offset > UINT64_MAX - shadow_base)
                return false;
            const uint64_t shadow_pc = shadow_base + output_instruction_offset;
            if (expanded_length > UINT64_MAX - shadow_pc) return false;
            const uint64_t after_instruction = shadow_pc + expanded_length;
            int64_t displacement = 0;
            if (target >= after_instruction) {
                const auto distance = target - after_instruction;
                if (distance > static_cast<uint64_t>(INT32_MAX)) return false;
                displacement = static_cast<int64_t>(distance);
            } else {
                const auto distance = after_instruction - target;
                if (distance > static_cast<uint64_t>(INT32_MAX) + 1) return false;
                displacement = -static_cast<int64_t>(distance - 1) - 1;
            }
            if (short_jcc) {
                output[output_instruction_offset] = 0x0f;
                output[output_instruction_offset + 1] =
                    static_cast<uint8_t>(0x80 | instruction.condition_code);
                const auto relative = static_cast<int32_t>(displacement);
                std::memcpy(output.data() + output_instruction_offset + 2,
                    &relative, sizeof(relative));
            } else {
                output[output_instruction_offset] = 0xe9;
                const auto relative = static_cast<int32_t>(displacement);
                std::memcpy(output.data() + output_instruction_offset + 1,
                    &relative, sizeof(relative));
            }
            continue;
        }
        if (!instruction.pc_relative_references.empty() && !location->linear)
            return false;
        for (const auto& reference : instruction.pc_relative_references) {
            uint64_t target = reference.target;
            if (!map_target(target, target)) return false;
            if (output_instruction_offset > UINT64_MAX - shadow_base) return false;
            const uint64_t shadow_pc = shadow_base + output_instruction_offset;
            if (instruction.length > UINT64_MAX - shadow_pc) return false;
            const uint64_t after_instruction = shadow_pc + instruction.length;
            int64_t displacement = 0;
            if (target >= after_instruction) {
                const auto distance = target - after_instruction;
                if (distance > static_cast<uint64_t>(INT64_MAX)) return false;
                displacement = static_cast<int64_t>(distance);
            } else {
                const auto distance = after_instruction - target;
                if (distance > static_cast<uint64_t>(INT64_MAX) + 1) return false;
                displacement = -static_cast<int64_t>(distance - 1) - 1;
            }

            const auto offset = output_instruction_offset +
                reference.displacement_offset;
            if (offset > output.size() ||
                reference.displacement_size > output.size() - offset)
                return false;
            switch (reference.displacement_size) {
                case 1: {
                    if (displacement < INT8_MIN || displacement > INT8_MAX) return false;
                    const auto value = static_cast<int8_t>(displacement);
                    std::memcpy(output.data() + offset, &value, sizeof(value));
                    break;
                }
                case 2: {
                    if (displacement < INT16_MIN || displacement > INT16_MAX) return false;
                    const auto value = static_cast<int16_t>(displacement);
                    std::memcpy(output.data() + offset, &value, sizeof(value));
                    break;
                }
                case 4: {
                    if (displacement < INT32_MIN || displacement > INT32_MAX) return false;
                    const auto value = static_cast<int32_t>(displacement);
                    std::memcpy(output.data() + offset, &value, sizeof(value));
                    break;
                }
                default:
                    return false;
            }
        }
    }
    return true;
}

} // namespace

static DynamicTranslation TranslatePublishedGuestCodeImpl(
        std::span<const uint8_t> code, GuestFsSlotResolver resolve_slot,
        uint64_t guest_base, uint64_t shadow_base) {
    if (code.empty()) throw std::runtime_error("cannot translate an empty code range");

    // The resolver is retained for source compatibility. Guest FS accesses
    // must use GuestThreadState; Windows TEB slot aliases are not equivalent
    // when the guest changes its FS base.
    (void)resolve_slot;

    const auto decoded = DecodeGuestCode(code, guest_base);
    ValidateGuestControlFlowTargets(decoded, guest_base, code.size(), true);
    DynamicTranslation result;
    std::vector<GuestInstructionSemantics> semantics;
    std::vector<uint8_t> dispatch_control_flow;
    std::vector<size_t> shadow_offsets;
    std::vector<size_t> shadow_lengths;
    semantics.reserve(decoded.size());
    dispatch_control_flow.reserve(decoded.size());
    shadow_offsets.reserve(decoded.size());
    shadow_lengths.reserve(decoded.size());
    size_t translated_size = 0;
    const auto append_pc_map = [&](GuestPcMapEntry entry) {
        if (entry.linear && !result.pc_map.empty()) {
            auto& previous = result.pc_map.back();
            if (previous.linear &&
                previous.shadow_offset + previous.shadow_length == entry.shadow_offset &&
                previous.guest_offset + previous.guest_length == entry.guest_offset) {
                previous.shadow_length += entry.shadow_length;
                previous.guest_length += entry.guest_length;
                return;
            }
        }
        result.pc_map.push_back(entry);
    };
    for (const auto& instruction : decoded) {
        const size_t offset = static_cast<size_t>(instruction.guest_address - guest_base);
        result.instruction_entries.push_back(offset);
        GuestInstructionSemantics item{};
        std::string error;
        if (!ClassifyGuestInstruction(instruction, item, error))
            throw std::runtime_error(error);
        bool dispatch_flow = item.kind == GuestInstructionKind::control_flow;
        bool expand_local_short_branch = false;
        if (dispatch_flow &&
            (item.control_flow == GuestControlFlowKind::direct_jump ||
             item.control_flow == GuestControlFlowKind::conditional_branch)) {
            if (!instruction.direct_control_flow_target)
                throw std::runtime_error("direct guest branch has no decoded target");
            dispatch_flow = *instruction.direct_control_flow_target < guest_base ||
                *instruction.direct_control_flow_target - guest_base >= code.size();
            if (!dispatch_flow && instruction.length == 2) {
                expand_local_short_branch =
                    (item.control_flow == GuestControlFlowKind::conditional_branch &&
                     instruction.has_condition_code && instruction.bytes[0] >= 0x70 &&
                     instruction.bytes[0] <= 0x7f) ||
                    (item.control_flow == GuestControlFlowKind::direct_jump &&
                     instruction.bytes[0] == 0xeb);
            }
        }
        GuestSegmentTranslation flow_replacement;
        if (dispatch_flow &&
            !EmitGuestInstruction(instruction, item, 0, 0, 0,
                flow_replacement, error))
            throw std::runtime_error(error);
        const size_t shadow_length = item.kind == GuestInstructionKind::segment
            ? item.segment.replacement_length
            : dispatch_flow ? flow_replacement.replacement.size()
            : expand_local_short_branch
                ? (item.control_flow == GuestControlFlowKind::conditional_branch ? 6 : 5)
                : instruction.length;
        if (!shadow_length || translated_size > SIZE_MAX - shadow_length)
            throw std::runtime_error("translated guest code size overflows");
        shadow_offsets.push_back(translated_size);
        shadow_lengths.push_back(shadow_length);
        const bool linear = item.kind == GuestInstructionKind::ordinary ||
            item.kind == GuestInstructionKind::breakpoint ||
            (item.kind == GuestInstructionKind::control_flow && !dispatch_flow &&
             !expand_local_short_branch);
        append_pc_map({translated_size, shadow_length, offset,
                       instruction.length, linear});
        if (dispatch_flow)
            result.control_flow_sites.push_back({offset, translated_size,
                instruction.length, item.control_flow});
        dispatch_control_flow.push_back(static_cast<uint8_t>(dispatch_flow));
        if (item.kind == GuestInstructionKind::syscall)
            result.syscall_sites.push_back(offset);
        if (item.kind == GuestInstructionKind::segment) {
            item.segment.site_offset = offset;
            item.segment.shadow_offset = translated_size;
            item.segment.replacement_length = static_cast<uint8_t>(shadow_length);
            result.shadow_instructions.push_back(item.segment);
        }
        semantics.push_back(item);
        translated_size += shadow_length;
    }

    result.bytes.assign(translated_size, 0x90);
    for (size_t index = 0; index < decoded.size(); ++index) {
        const auto& instruction = decoded[index];
        const auto guest_offset = static_cast<size_t>(instruction.guest_address - guest_base);
        std::copy_n(code.begin() + static_cast<std::ptrdiff_t>(guest_offset),
            instruction.length, result.bytes.begin() +
                static_cast<std::ptrdiff_t>(shadow_offsets[index]));
    }
    if (!RelocatePcRelativeReferences(result.bytes, decoded, result.pc_map,
                                      guest_base, shadow_base))
        throw std::runtime_error("dynamic PC-relative reference is out of shadow range");

    for (size_t index = 0; index < decoded.size(); ++index) {
        const auto& instruction = decoded[index];
        const auto& item = semantics[index];
        const auto shadow_offset = shadow_offsets[index];
        if (item.kind == GuestInstructionKind::control_flow) {
            if (!dispatch_control_flow[index]) continue;
            GuestSegmentTranslation emitted{};
            std::string error;
            if (!EmitGuestInstruction(instruction, item,
                    0, 0, 0, emitted, error) ||
                emitted.replacement.size() != shadow_lengths[index])
                throw std::runtime_error(error.empty()
                    ? "guest control-flow dispatcher emitted an invalid trap"
                    : error);
            std::copy(emitted.replacement.begin(), emitted.replacement.end(),
                result.bytes.begin() + static_cast<std::ptrdiff_t>(shadow_offset));
            continue;
        }
        if (item.kind == GuestInstructionKind::syscall) {
            GuestSegmentTranslation emitted{};
            std::string error;
            const uintptr_t site_address = shadow_base + shadow_offset;
            if (!EmitGuestInstruction(instruction, item, site_address, 0, 0,
                    emitted, error) || emitted.replacement.size() != instruction.length)
                throw std::runtime_error(error.empty()
                    ? "guest SYSCALL gateway emitted an invalid replacement" : error);
            std::copy(emitted.replacement.begin(), emitted.replacement.end(),
                result.bytes.begin() + static_cast<std::ptrdiff_t>(shadow_offset));
        }
    }
    return result;
}

DynamicTranslation TranslatePublishedGuestCode(std::span<const uint8_t> code,
                                                GuestFsSlotResolver resolve_slot,
                                                uint64_t guest_base,
                                                uint64_t shadow_base) {
    return TranslatePublishedGuestCodeImpl(code, resolve_slot, guest_base, shadow_base);
}

static int translate_published_guest_code_to_shadow(void* guest_code, void* shadow_buffer,
        size_t shadow_capacity, size_t length, size_t* translated_length) noexcept {
    if (translated_length) *translated_length = 0;
    if (!guest_code || !shadow_buffer || !translated_length || !length ||
        length > 16 * 1024 * 1024 || shadow_capacity < length)
        return -1;
    const auto* source = static_cast<const uint8_t*>(guest_code);
    auto* destination = static_cast<uint8_t*>(shadow_buffer);
    const auto source_address = reinterpret_cast<uintptr_t>(source);
    const auto destination_address = reinterpret_cast<uintptr_t>(destination);
    if (length > (std::numeric_limits<uintptr_t>::max)() - source_address ||
        shadow_capacity > (std::numeric_limits<uintptr_t>::max)() - destination_address ||
        (source_address < destination_address + shadow_capacity &&
         destination_address < source_address + length))
        return -1;
    try {
        const std::vector<uint8_t> snapshot(source, source + length);
        if (std::memcmp(source, snapshot.data(), length) != 0 ||
            std::memcmp(destination, snapshot.data(), length) != 0)
            return -1;
        auto translated = TranslatePublishedGuestCodeImpl(
            std::span<const uint8_t>(snapshot.data(), snapshot.size()),
            nullptr, source_address, destination_address);
        std::vector<winand_guest_pc_map_entry> pc_map;
        pc_map.reserve(translated.pc_map.size());
        for (const auto& entry : translated.pc_map) {
            pc_map.push_back({entry.shadow_offset, entry.shadow_length,
                entry.guest_offset, entry.guest_length,
                static_cast<uint8_t>(entry.linear),
                static_cast<uint8_t>(entry.continuation)});
        }
        if (winand_guest_jit_record_shadow_pc_map(
                pc_map.data(), pc_map.size()) < 0)
            return -1;
        if (winand_guest_jit_record_instruction_entries(
                translated.instruction_entries.data(),
                translated.instruction_entries.size()) < 0)
            return -1;
        for (const auto& shadow : translated.shadow_instructions) {
            if (!publish_shadow_thunk(shadow,
                    reinterpret_cast<uintptr_t>(shadow_buffer),
                    reinterpret_cast<uintptr_t>(guest_code), translated.bytes))
                return -1;
        }
        // The syscall registrar checks the actual shadow bytes for the UD2
        // gateway. Publish the completed private staging buffer before
        // recording traps; failed publication discards this unpublished shadow.
        if (translated.bytes.size() > shadow_capacity ||
            std::memcmp(source, snapshot.data(), length) != 0 ||
            std::memcmp(destination, snapshot.data(), length) != 0)
            return -1;
        std::memcpy(destination, translated.bytes.data(), translated.bytes.size());
        for (const auto site : translated.syscall_sites) {
            if (winand_guest_jit_record_syscall_site(site) != 0) return -1;
        }
        for (const auto& site : translated.control_flow_sites) {
            if (winand_guest_jit_record_control_flow_site(
                    site.instruction_offset, site.shadow_offset,
                    site.instruction_length,
                    static_cast<uint8_t>(site.kind)) != 0)
                return -1;
        }
        // The producer must hold its code publication lock while this callback
        // runs. Recheck the immutable source after staging metadata.
        if (std::memcmp(source, snapshot.data(), length) != 0)
            return -1;
        if (::GetEnvironmentVariableA("WINAND_WUGE_TRACE_PUBLICATION", nullptr, 0) != 0) {
            static std::atomic<uint64_t> reports{0};
            const auto sequence = reports.fetch_add(1, std::memory_order_relaxed);
            if (sequence < 64) {
                std::fprintf(stderr,
                    "[WinAnd WUGE translation] seq=%llu code=%p bytes=%zu "
                    "thread_accesses=%zu syscall_sites=%zu result=success\n",
                    static_cast<unsigned long long>(sequence), guest_code,
                    length, translated.translated_thread_accesses,
                    translated.syscall_sites.size());
            }
        }
        *translated_length = translated.bytes.size();
        return 0;
    } catch (const std::exception& failure) {
        ReportTranslationFailure(failure.what());
        return -1;
    } catch (...) {
        ReportTranslationFailure("unknown exception");
        return -1;
    }
}

int TranslatePublishedGuestCodeToShadow(void* guest_code, void* shadow_buffer,
        size_t shadow_capacity, size_t source_length,
        size_t* translated_length) noexcept {
    return translate_published_guest_code_to_shadow(
        guest_code, shadow_buffer, shadow_capacity, source_length, translated_length);
}

bool BeginGuestIndirectCall(
        const DecodedInstruction& instruction,
        const GuestRegisterContext& registers,
        uint64_t guest_fs_base, uint64_t guest_gs_base,
        GuestIndirectTargetReader read_target, void* reader_context,
        GuestIndirectCallScope& scope, std::string& error) {
    if (scope.entry_) {
        error = "indirect-call lease scope is already active";
        return false;
    }
    if (!instruction.is_call || !instruction.is_indirect_branch) {
        error = "indirect call dispatch requires a decoded indirect CALL";
        return false;
    }
    uint64_t guest_target = 0;
    if (!ResolveGuestIndirectBranchTarget(instruction, registers,
            guest_fs_base, guest_gs_base, read_target, reader_context,
            guest_target, error))
        return false;
    auto* shadow_entry = winand_guest_jit_call_begin(
        reinterpret_cast<const void*>(guest_target));
    if (!shadow_entry) {
        error = "indirect guest target has no current published generation";
        return false;
    }
    scope.entry_ = shadow_entry;
    scope.owner_thread_ = ::GetCurrentThreadId();
    error.clear();
    return true;
}

GuestIndirectCallScope::~GuestIndirectCallScope() {
    if (!entry_) return;
    if (owner_thread_ != ::GetCurrentThreadId()) {
        ReportTranslationFailure(
            "indirect-call lease scope left its owning thread before destruction");
        return;
    }
    winand_guest_jit_call_end();
    entry_ = nullptr;
    owner_thread_ = 0;
}

namespace {

thread_local DWORD last_guest_indirect_read_error = ERROR_SUCCESS;
thread_local SIZE_T last_guest_indirect_read_bytes = 0;

bool read_guest_call_target(uint64_t address, uint64_t& target,
                            void*) noexcept {
    last_guest_indirect_read_error = ERROR_SUCCESS;
    last_guest_indirect_read_bytes = 0;
    const BOOL read = ::ReadProcessMemory(::GetCurrentProcess(),
        reinterpret_cast<const void*>(static_cast<uintptr_t>(address)),
        &target, sizeof(target), &last_guest_indirect_read_bytes);
    if (read == FALSE || last_guest_indirect_read_bytes != sizeof(target)) {
        last_guest_indirect_read_error = ::GetLastError();
        if (read != FALSE && last_guest_indirect_read_error == ERROR_SUCCESS)
            last_guest_indirect_read_error = ERROR_PARTIAL_COPY;
        return false;
    }
    return true;
}

bool trace_guest_indirect_control_flow() noexcept {
    static const bool enabled = [] {
        char value[2]{};
        return ::GetEnvironmentVariableA(
            "WINAND_WUGE_TRACE_CONTROL_FLOW", value, 2) == 1 && value[0] == '1';
    }();
    return enabled;
}

void report_guest_indirect_control_flow_failure(const char* reason,
        uintptr_t guest_pc, const uint8_t* instruction, size_t instruction_length,
        const DecodedInstruction* decoded, const GuestRegisterContext* registers,
        uint64_t effective_address, uint64_t target, const char* detail) noexcept {
    if (!trace_guest_indirect_control_flow()) return;
    static std::atomic<uint64_t> reports{0};
    const auto sequence = reports.fetch_add(1, std::memory_order_relaxed);
    if (sequence >= 64) return;

    char bytes[DecodedInstruction::kMaximumLength * 3 + 1]{};
    size_t cursor = 0;
    for (size_t i = 0; i < instruction_length && i < DecodedInstruction::kMaximumLength; ++i) {
        const int written = std::snprintf(bytes + cursor, sizeof(bytes) - cursor,
            "%s%02x", i ? " " : "", instruction[i]);
        if (written <= 0 || static_cast<size_t>(written) >= sizeof(bytes) - cursor)
            break;
        cursor += static_cast<size_t>(written);
    }

    const auto* operand = decoded && decoded->indirect_control_flow_operand
        ? &*decoded->indirect_control_flow_operand : nullptr;
    std::fprintf(stderr,
        "[WinAnd WUGE indirect] failure seq=%llu reason=%s guest=%p bytes=[%s] "
        "length=%zu operand=%s reg=%u base=%u index=%u scale=%u addr-width=%u "
        "rip-relative=%u segment=%u displacement=%llx effective=%llx target=%llx "
        "rax=%llx rcx=%llx rdx=%llx rbx=%llx rsp=%llx rbp=%llx rsi=%llx rdi=%llx "
        "r8=%llx r9=%llx r10=%llx r11=%llx r12=%llx r13=%llx r14=%llx r15=%llx "
        "read-error=%lu read-bytes=%zu detail=%s\n",
        static_cast<unsigned long long>(sequence), reason,
        reinterpret_cast<void*>(guest_pc), bytes, instruction_length,
        operand ? (operand->is_memory ? "memory" : "register") : "unknown",
        operand ? operand->register_index : 0xff,
        operand ? operand->base_register : 0xff,
        operand ? operand->index_register : 0xff,
        operand ? operand->scale : 0,
        operand ? operand->address_width_bits : 0,
        operand && operand->instruction_pointer_relative ? 1u : 0u,
        operand && operand->segment_override
            ? static_cast<unsigned>(*operand->segment_override) + 1u : 0u,
        static_cast<unsigned long long>(operand ? operand->displacement : 0),
        static_cast<unsigned long long>(effective_address),
        static_cast<unsigned long long>(target),
        static_cast<unsigned long long>(registers ? registers->general[0] : 0),
        static_cast<unsigned long long>(registers ? registers->general[1] : 0),
        static_cast<unsigned long long>(registers ? registers->general[2] : 0),
        static_cast<unsigned long long>(registers ? registers->general[3] : 0),
        static_cast<unsigned long long>(registers ? registers->general[4] : 0),
        static_cast<unsigned long long>(registers ? registers->general[5] : 0),
        static_cast<unsigned long long>(registers ? registers->general[6] : 0),
        static_cast<unsigned long long>(registers ? registers->general[7] : 0),
        static_cast<unsigned long long>(registers ? registers->general[8] : 0),
        static_cast<unsigned long long>(registers ? registers->general[9] : 0),
        static_cast<unsigned long long>(registers ? registers->general[10] : 0),
        static_cast<unsigned long long>(registers ? registers->general[11] : 0),
        static_cast<unsigned long long>(registers ? registers->general[12] : 0),
        static_cast<unsigned long long>(registers ? registers->general[13] : 0),
        static_cast<unsigned long long>(registers ? registers->general[14] : 0),
        static_cast<unsigned long long>(registers ? registers->general[15] : 0),
        static_cast<unsigned long>(last_guest_indirect_read_error),
        static_cast<size_t>(last_guest_indirect_read_bytes),
        detail ? detail : "");
    std::fflush(stderr);
}

uint64_t guest_indirect_effective_address(const DecodedInstruction& decoded,
        const GuestRegisterContext& registers, uint64_t guest_fs_base,
        uint64_t guest_gs_base) noexcept {
    if (!decoded.indirect_control_flow_operand) return 0;
    const auto& operand = *decoded.indirect_control_flow_operand;
    if (!operand.is_memory) return 0;
    uint64_t offset = static_cast<uint64_t>(operand.displacement);
    if (operand.instruction_pointer_relative) {
        offset += decoded.guest_address + decoded.length;
    } else if (operand.base_register < registers.general.size()) {
        offset += registers.general[operand.base_register];
    }
    if (operand.index_register < registers.general.size())
        offset += registers.general[operand.index_register] * operand.scale;
    if (operand.address_width_bits == 32) offset = static_cast<uint32_t>(offset);
    if (operand.segment_override == SegmentRegister::fs) offset += guest_fs_base;
    else if (operand.segment_override == SegmentRegister::gs) offset += guest_gs_base;
    return offset;
}

bool read_guest_stack_word(uintptr_t address, uintptr_t& value) noexcept {
    SIZE_T bytes_read = 0;
    return ::ReadProcessMemory(::GetCurrentProcess(),
        reinterpret_cast<const void*>(address), &value, sizeof(value),
        &bytes_read) != FALSE && bytes_read == sizeof(value);
}

bool write_guest_stack_word(uintptr_t address, uintptr_t value) noexcept {
    SIZE_T bytes_written = 0;
    return ::WriteProcessMemory(::GetCurrentProcess(),
        reinterpret_cast<void*>(address), &value, sizeof(value),
        &bytes_written) != FALSE && bytes_written == sizeof(value);
}

GuestRegisterContext guest_registers_from_context(const CONTEXT& cpu) noexcept {
    GuestRegisterContext registers{};
    registers.general = {cpu.Rax, cpu.Rcx, cpu.Rdx, cpu.Rbx,
        cpu.Rsp, cpu.Rbp, cpu.Rsi, cpu.Rdi, cpu.R8, cpu.R9, cpu.R10,
        cpu.R11, cpu.R12, cpu.R13, cpu.R14, cpu.R15};
    return registers;
}

bool evaluate_guest_condition(uint8_t condition, uint64_t flags) noexcept {
    constexpr uint64_t carry = 1ull << 0;
    constexpr uint64_t parity = 1ull << 2;
    constexpr uint64_t zero = 1ull << 6;
    constexpr uint64_t sign = 1ull << 7;
    constexpr uint64_t overflow = 1ull << 11;
    const bool cf = (flags & carry) != 0;
    const bool pf = (flags & parity) != 0;
    const bool zf = (flags & zero) != 0;
    const bool sf = (flags & sign) != 0;
    const bool of = (flags & overflow) != 0;
    switch (condition & 0x0f) {
        case 0: return of;
        case 1: return !of;
        case 2: return cf;
        case 3: return !cf;
        case 4: return zf;
        case 5: return !zf;
        case 6: return cf || zf;
        case 7: return !cf && !zf;
        case 8: return sf;
        case 9: return !sf;
        case 10: return pf;
        case 11: return !pf;
        case 12: return sf != of;
        case 13: return sf == of;
        case 14: return zf || sf != of;
        case 15: return !zf && sf == of;
    }
    return false;
}

} // namespace

int DispatchGuestControlFlow(uintptr_t guest_pc,
        const uint8_t* original_instruction, size_t instruction_length,
        uint8_t control_flow_kind, void* host_context) noexcept {
    if (!guest_pc || !original_instruction || !instruction_length ||
        instruction_length > DecodedInstruction::kMaximumLength || !host_context)
        return 0;
    auto& cpu = *static_cast<CONTEXT*>(host_context);
    try {
        const auto decoded = DecodeGuestInstruction(
            std::span<const uint8_t>(original_instruction, instruction_length),
            guest_pc);
        if (decoded.length != instruction_length) return 0;
        const auto kind = static_cast<GuestControlFlowKind>(control_flow_kind);
        const auto transfer_to_target = [&](uint64_t target) {
            if (!target || target > UINTPTR_MAX) return false;
            const auto* const guest_target = reinterpret_cast<const void*>(
                static_cast<uintptr_t>(target));
            if (winand_is_guest_host_function(static_cast<uintptr_t>(target))) {
                auto* const shadow_return = winand_guest_jit_guest_host_tail_transfer(
                    reinterpret_cast<void*>(static_cast<uintptr_t>(cpu.Rsp)));
                if (!shadow_return) return false;
                cpu.Rip = target;
                return true;
            }
            auto* entry = winand_guest_jit_current_shadow_entry(guest_target);
            if (!entry)
                entry = winand_guest_jit_current_shadow_thunk_entry(guest_target);
            if (!entry) entry = winand_guest_jit_guest_tail_transfer(guest_target);
            if (!entry) return false;
            cpu.Rip = reinterpret_cast<uintptr_t>(entry);
            return true;
        };
        if (kind == GuestControlFlowKind::loop_branch && decoded.is_loop_branch &&
            decoded.is_conditional_branch && decoded.direct_control_flow_target) {
            if (guest_pc > UINTPTR_MAX - decoded.length) return 0;
            const uint8_t opcode = decoded.opcode;
            uint64_t count = cpu.Rcx;
            if (decoded.address_width_bits == 32)
                count = static_cast<uint32_t>(count);
            if (opcode != 0xe3) {
                count = decoded.address_width_bits == 32
                    ? static_cast<uint32_t>(count - 1)
                    : count - 1;
                cpu.Rcx = count;
            }
            const bool nonzero = count != 0;
            const bool zero_flag = (cpu.EFlags & (1ull << 6)) != 0;
            bool take = false;
            switch (opcode) {
                case 0xe0: take = nonzero && !zero_flag; break; // LOOPNE/LOOPNZ
                case 0xe1: take = nonzero && zero_flag; break;  // LOOPE/LOOPZ
                case 0xe2: take = nonzero; break;               // LOOP
                case 0xe3: take = !nonzero; break;              // JCXZ/JECXZ/JRCXZ
                default: return 0;
            }
            const uint64_t target = take
                ? *decoded.direct_control_flow_target
                : guest_pc + decoded.length;
            return transfer_to_target(target) ? 1 : 0;
        }

        if (kind == GuestControlFlowKind::conditional_branch &&
            decoded.is_conditional_branch && decoded.has_condition_code &&
            decoded.direct_control_flow_target) {
            if (guest_pc > UINTPTR_MAX - decoded.length) return 0;
            const uint64_t target = evaluate_guest_condition(
                decoded.condition_code, cpu.EFlags)
                ? *decoded.direct_control_flow_target
                : guest_pc + decoded.length;
            return transfer_to_target(target) ? 1 : 0;
        }

        if (kind == GuestControlFlowKind::direct_jump &&
            decoded.is_unconditional_branch && !decoded.is_indirect_branch &&
            !decoded.is_call && decoded.direct_control_flow_target)
            return transfer_to_target(*decoded.direct_control_flow_target) ? 1 : 0;

        if (kind == GuestControlFlowKind::call && decoded.is_call) {
            if (guest_pc > UINTPTR_MAX - decoded.length || cpu.Rsp < sizeof(uintptr_t))
                return 0;
            uint64_t target = 0;
            if (decoded.direct_control_flow_target) {
                target = *decoded.direct_control_flow_target;
            } else {
                const auto* const thread = winand_guest_thread_state_peek();
                if (!thread) return 0;
                const auto registers = guest_registers_from_context(cpu);
                std::string error;
                if (!ResolveGuestIndirectBranchTarget(decoded, registers,
                        thread->guest_fs_base, thread->guest_gs_base,
                        read_guest_call_target, nullptr, target, error))
                    return 0;
            }
            if (target <= UINTPTR_MAX &&
                winand_is_guest_host_function(static_cast<uintptr_t>(target))) {
                auto* const shadow_return = winand_guest_jit_current_shadow_entry(
                    reinterpret_cast<const void*>(guest_pc + decoded.length));
                if (!shadow_return) return 0;
                const uintptr_t guest_stack = static_cast<uintptr_t>(cpu.Rsp) -
                    sizeof(uintptr_t);
                if (!write_guest_stack_word(guest_stack,
                        reinterpret_cast<uintptr_t>(shadow_return)))
                    return 0;
                cpu.Rsp = guest_stack;
                cpu.Rip = static_cast<uintptr_t>(target);
                return 1;
            }
            auto* const entry = winand_guest_jit_guest_call_begin(
                reinterpret_cast<const void*>(static_cast<uintptr_t>(target)),
                reinterpret_cast<const void*>(guest_pc + decoded.length));
            if (!entry) return 0;
            const uintptr_t guest_stack = static_cast<uintptr_t>(cpu.Rsp) -
                sizeof(uintptr_t);
            if (!write_guest_stack_word(guest_stack,
                    static_cast<uintptr_t>(guest_pc + decoded.length))) {
                winand_guest_jit_call_end();
                return 0;
            }
            cpu.Rsp = guest_stack;
            cpu.Rip = reinterpret_cast<uintptr_t>(entry);
            return 1;
        }

        if (kind == GuestControlFlowKind::indirect_jump &&
            decoded.is_indirect_branch && decoded.is_unconditional_branch &&
            !decoded.is_call) {
            const auto* const thread = winand_guest_thread_state_peek();
            if (!thread) {
                report_guest_indirect_control_flow_failure("missing-guest-thread-state",
                    guest_pc, original_instruction, instruction_length, &decoded,
                    nullptr, 0, 0, nullptr);
                return 0;
            }
            const auto registers = guest_registers_from_context(cpu);
            const auto effective_address = guest_indirect_effective_address(decoded,
                registers, thread->guest_fs_base, thread->guest_gs_base);
            uint64_t target = 0;
            std::string error;
            if (!ResolveGuestIndirectBranchTarget(decoded, registers,
                    thread->guest_fs_base, thread->guest_gs_base,
                    read_guest_call_target, nullptr, target, error)) {
                report_guest_indirect_control_flow_failure("target-resolution-failed",
                    guest_pc, original_instruction, instruction_length, &decoded,
                    &registers, effective_address, 0, error.c_str());
                return 0;
            }
            if (!target || target > UINTPTR_MAX) {
                report_guest_indirect_control_flow_failure("target-out-of-range",
                    guest_pc, original_instruction, instruction_length, &decoded,
                    &registers, effective_address, target, nullptr);
                return 0;
            }
            if (transfer_to_target(target)) return 1;
            report_guest_indirect_control_flow_failure("target-transfer-failed",
                guest_pc, original_instruction, instruction_length, &decoded,
                &registers, effective_address, target, nullptr);
            return 0;
        }

        if (kind == GuestControlFlowKind::return_from_call && decoded.is_return) {
            constexpr size_t kReturnAddressSize = sizeof(uintptr_t);
            if (cpu.Rsp > UINTPTR_MAX - kReturnAddressSize) return 0;
            size_t stack_adjustment = kReturnAddressSize;
            if (instruction_length == 3 && original_instruction[0] == 0xc2) {
                const uint16_t immediate = static_cast<uint16_t>(
                    original_instruction[1] |
                    (static_cast<uint16_t>(original_instruction[2]) << 8));
                stack_adjustment += immediate;
            }
            if (cpu.Rsp > UINTPTR_MAX - stack_adjustment) return 0;
            uintptr_t guest_return_pc = 0;
            if (!read_guest_stack_word(static_cast<uintptr_t>(cpu.Rsp),
                    guest_return_pc))
                return 0;
            auto* destination = winand_guest_jit_guest_return(
                reinterpret_cast<const void*>(guest_return_pc));
            if (destination) {
                cpu.Rsp += stack_adjustment;
                cpu.Rip = reinterpret_cast<uintptr_t>(destination);
                return 1;
            }
            if (!winand_guest_jit_guest_root_return(
                    reinterpret_cast<const void*>(guest_return_pc)))
                return 0;
            cpu.Rsp += stack_adjustment;
            cpu.Rip = guest_return_pc;
            return 1;
        }
    } catch (...) {
        return 0;
    }
    return 0;
}

namespace {

template<class TTranslated>
std::optional<std::vector<char>> BuildStaticShadowUnwindFrame(
        const void* guest_entry, size_t code_size, uintptr_t shadow_base,
        const TTranslated& translated, size_t& fde_offset) {
    winand_guest_unwind_program_info info{};
    const int query = winand_guest_jit_copy_static_unwind_program(
        guest_entry, &info, nullptr, 0, nullptr, 0);
    if (query <= 0 || info.function_begin != reinterpret_cast<uintptr_t>(guest_entry) ||
        info.function_end <= info.function_begin ||
        info.function_end - info.function_begin > code_size ||
        !info.code_alignment ||
        info.cie_instruction_size > 1024 * 1024 ||
        info.fde_instruction_size > 1024 * 1024)
        return std::nullopt;

    std::vector<char> cie(info.cie_instruction_size);
    std::vector<char> fde(info.fde_instruction_size);
    if (winand_guest_jit_copy_static_unwind_program(guest_entry, &info,
            cie.data(), cie.size(), fde.data(), fde.size()) != 1)
        return std::nullopt;

    winand::elf::detail::EhFrameCfiProgram program{};
    program.function_begin = info.function_begin;
    program.function_end = info.function_end;
    program.code_alignment = info.code_alignment;
    program.data_alignment = info.data_alignment;
    program.return_register = info.return_register;
    program.cie_instructions = std::move(cie);
    program.fde_instructions = std::move(fde);
    program.has_personality_augmentation = info.has_personality_augmentation != 0;
    program.has_lsda_encoding = info.has_lsda_encoding != 0;
    program.has_fde_augmentation = info.has_fde_augmentation != 0;
    program.has_signal_frame = info.has_signal_frame != 0;
    program.has_legacy_eh_augmentation = info.has_legacy_eh_augmentation != 0;

    std::vector<winand::elf::detail::EhFrameShadowPcMapping> mappings;
    mappings.reserve(translated.pc_map.size());
    for (const auto& entry : translated.pc_map) {
        mappings.push_back({entry.shadow_offset, entry.shadow_length,
            entry.guest_offset, entry.guest_length, entry.linear, entry.continuation});
    }
    size_t shadow_function_end = 0;
    if (!winand::elf::detail::cfi_detail::MapGuestOffsetToShadow(mappings,
            static_cast<size_t>(info.function_end - info.function_begin),
            shadow_function_end) || !shadow_function_end)
        return std::nullopt;
    auto frame = winand::elf::detail::BuildShadowEhFrame(program, mappings,
        shadow_base, shadow_function_end);
    if (!frame || frame->size() < 12) return std::nullopt;
    std::uint32_t cie_length = 0;
    for (unsigned index = 0; index < 4; ++index)
        cie_length |= static_cast<std::uint32_t>(
            static_cast<unsigned char>((*frame)[index])) << (index * 8);
    if (cie_length > frame->size() - 8) return std::nullopt;
    fde_offset = 4 + cie_length;
    return frame;
}

} // namespace

int BIONIC_CALL PrepareStaticGuestFunction(const void* guest_entry,
                                          size_t code_size) noexcept {
    const auto reject = [&](const char* reason) noexcept {
        std::fprintf(stderr,
            "[WinAnd WUGE] static function preparation failed: entry=%p size=%zu reason=%s\n",
            guest_entry, code_size, reason);
        std::fflush(stderr);
        return -1;
    };
    if (!guest_entry || !code_size || code_size > 1024 * 1024)
        return reject("invalid source range or size limit exceeded");
    const auto* const source_bytes = static_cast<const uint8_t*>(guest_entry);
    try {
        DecodeGuestCode(std::span<const uint8_t>(source_bytes, code_size),
                        reinterpret_cast<uintptr_t>(guest_entry));
    } catch (const std::exception&) {
        size_t trimmed = code_size;
        bool decoded_prefix = false;
        while (trimmed && (source_bytes[trimmed - 1] == 0x00 ||
                           source_bytes[trimmed - 1] == 0x90)) {
            --trimmed;
            try {
                DecodeGuestCode(std::span<const uint8_t>(source_bytes, trimmed),
                                reinterpret_cast<uintptr_t>(guest_entry));
                decoded_prefix = true;
                break;
            } catch (const std::exception&) {
            }
        }
        if (!decoded_prefix)
            return reject("source range contains undecodable instructions");
        code_size = trimmed;
    }
    if (winand_guest_jit_has_image_shadow(guest_entry, code_size, DispatchGuestControlFlow))
        return 0;
    const auto page_size = [] {
        SYSTEM_INFO info{};
        ::GetSystemInfo(&info);
        return static_cast<size_t>(info.dwPageSize);
    }();
    if (!page_size || code_size > (SIZE_MAX - (page_size - 1)) / 3)
        return reject("invalid page size or shadow-size overflow");
    const size_t shadow_capacity = code_size * 3;
    SYSTEM_INFO allocation_info{};
    ::GetSystemInfo(&allocation_info);
    const size_t allocation_granularity = allocation_info.dwAllocationGranularity;
    if (!allocation_granularity ||
        shadow_capacity > SIZE_MAX - (allocation_granularity - 1))
        return reject("invalid allocation granularity or shadow-size overflow");
    size_t allocation_size =
        (shadow_capacity + allocation_granularity - 1) /
            allocation_granularity * allocation_granularity;
    auto allocation = AllocateShadowNear(reinterpret_cast<uintptr_t>(guest_entry),
        allocation_size, allocation_granularity);
    void* shadow = allocation.address;
    if (!shadow) {
        std::fprintf(stderr,
            "[WinAnd WUGE] nearby shadow allocation exhausted: entry=%p size=%zu win32=%lu\n",
            guest_entry, allocation_size, static_cast<unsigned long>(allocation.error));
        return reject("could not allocate a nearby shadow mapping");
    }
    size_t shadow_metadata_size = 0;
    auto release_shadow = [&] {
        if (shadow) {
            // Static segment thunks are staged before shadow publication. If
            // any later step fails, remove their pending owner metadata too.
            if (shadow_metadata_size)
                winand_unregister_guest_shadow_range(shadow, shadow_metadata_size);
			if (allocation.preserve_placeholder_on_release)
				::VirtualFree(shadow, allocation_size,
					MEM_RELEASE | kMemPreservePlaceholder);
			else if (allocation.decommit_on_release)
				::VirtualFree(shadow, allocation_size, MEM_DECOMMIT);
			else
				::VirtualFree(shadow, 0, MEM_RELEASE);
            shadow = nullptr;
        }
    };
    const auto* source = static_cast<const uint8_t*>(guest_entry);
    std::vector<uint8_t> bytes;
    try {
        bytes.assign(source, source + code_size);
        auto translated = TranslatePublishedGuestCode(bytes, nullptr,
            reinterpret_cast<uintptr_t>(guest_entry), reinterpret_cast<uintptr_t>(shadow));
        // Reserve a full fixed-stride slot for every emitted segment thunk.
        // If the initial code allocation has insufficient tail space, grow the
        // same shadow allocation before registering any metadata, then
        // retranslate because PC-relative fixups depend on its final address.
        size_t required_tail = 0;
        for (size_t index = 0; index < translated.shadow_instructions.size(); ++index) {
            constexpr size_t slot_overhead = winand::guest::kGuestTlsThunkStride + 15;
            if (required_tail > SIZE_MAX - slot_overhead)
                throw std::runtime_error("static segment-thunk capacity overflows");
            required_tail += slot_overhead;
        }
        if (translated.bytes.size() > SIZE_MAX - required_tail)
            throw std::runtime_error("static shadow capacity overflows");
        const size_t required_size = translated.bytes.size() + required_tail;
        if (required_size > allocation_size) {
            if (required_size > SIZE_MAX - (allocation_granularity - 1))
                throw std::runtime_error("static shadow allocation alignment overflows");
            release_shadow();
            allocation_size = (required_size + allocation_granularity - 1) /
                allocation_granularity * allocation_granularity;
            allocation = AllocateShadowNear(reinterpret_cast<uintptr_t>(guest_entry),
                allocation_size, allocation_info.dwAllocationGranularity);
            shadow = allocation.address;
            if (!shadow) {
                std::fprintf(stderr,
                    "[WinAnd WUGE] nearby shadow growth exhausted: entry=%p size=%zu win32=%lu\n",
                    guest_entry, allocation_size, static_cast<unsigned long>(allocation.error));
                return reject("could not grow the shadow allocation for segment thunks");
            }
            translated = TranslatePublishedGuestCode(bytes, nullptr,
                reinterpret_cast<uintptr_t>(guest_entry),
                reinterpret_cast<uintptr_t>(shadow));
            const size_t retranslated_tail =
                translated.shadow_instructions.size() *
                    (winand::guest::kGuestTlsThunkStride + 15);
            if (translated.bytes.size() > SIZE_MAX - retranslated_tail ||
                translated.bytes.size() + retranslated_tail > allocation_size ||
                translated.shadow_instructions.size() != required_tail /
                    (winand::guest::kGuestTlsThunkStride + 15)) {
                release_shadow();
                return reject("retranslated shadow changed its segment-thunk requirements");
            }
        }
        // Static-image publication now stages syscall gateway records in the
        // same atomic transaction as its source map and control-flow traps.
        // Segment-base instructions continue to use owner-bound GuestThreadState
        // thunks shared with dynamic code.
        const size_t translated_code_size = translated.bytes.size();
        shadow_metadata_size = translated_code_size;
        for (const auto& instruction : translated.shadow_instructions) {
            std::string thunk_error;
            if (!publish_static_shadow_thunk(instruction,
                    reinterpret_cast<uintptr_t>(shadow),
                    reinterpret_cast<uintptr_t>(guest_entry),
                    translated_code_size, allocation_size,
                    translated.bytes, thunk_error)) {
                release_shadow();
                return reject(thunk_error.empty()
                    ? "could not publish a guest segment-base thunk"
                    : thunk_error.c_str());
            }
        }
        if (translated.bytes.size() > allocation_size) {
            release_shadow();
            return reject("translated code exceeds the shadow allocation");
        }
        std::memcpy(shadow, translated.bytes.data(), translated.bytes.size());
        DWORD previous = 0;
        if (!::VirtualProtect(shadow, allocation_size, PAGE_EXECUTE_READ, &previous) ||
            !::FlushInstructionCache(::GetCurrentProcess(), shadow,
                translated.bytes.size())) {
            release_shadow();
            return reject("could not protect or flush the translated shadow");
        }

        std::vector<winand_guest_pc_map_entry> pc_map;
        pc_map.reserve(translated.pc_map.size());
        for (const auto& entry : translated.pc_map) {
            pc_map.push_back({entry.shadow_offset, entry.shadow_length,
                entry.guest_offset, entry.guest_length,
                static_cast<uint8_t>(entry.linear),
                static_cast<uint8_t>(entry.continuation)});
        }
        std::vector<winand_guest_control_flow_site> control_flow_sites;
        control_flow_sites.reserve(translated.control_flow_sites.size());
        for (const auto& site : translated.control_flow_sites) {
            control_flow_sites.push_back({site.instruction_offset,
                site.shadow_offset, site.instruction_length,
                static_cast<uint8_t>(site.kind)});
        }
        size_t unwind_fde_offset = 0;
        auto unwind_frame = BuildStaticShadowUnwindFrame(guest_entry, code_size,
            reinterpret_cast<uintptr_t>(shadow), translated, unwind_fde_offset);
        bool unwind_staged = false;
        if (unwind_frame) {
            if (winand_guest_jit_stage_unwind_info(guest_entry, unwind_frame->data(),
                    unwind_frame->size(), unwind_fde_offset) != 0) {
                release_shadow();
                return reject("could not stage translated shadow unwind metadata");
            }
            unwind_staged = true;
        }
        struct PendingUnwindCleanup final {
            const void* guest_entry;
            bool active;
            ~PendingUnwindCleanup() {
                if (active) winand_guest_jit_cancel_staged_unwind_info(guest_entry);
            }
        } pending_unwind_cleanup{guest_entry, unwind_staged};
        const int publication = winand_guest_jit_publish_image_code_with_dispatcher_and_syscalls(
            guest_entry, code_size, shadow, allocation_size, translated_code_size,
            pc_map.data(), pc_map.size(), translated.instruction_entries.data(),
            translated.instruction_entries.size(), translated.syscall_sites.data(),
            translated.syscall_sites.size(), control_flow_sites.data(),
            control_flow_sites.size(), DispatchGuestControlFlow);
        if (publication == 0) {
            shadow = nullptr;
            return 0;
        }
        release_shadow();
        if (publication == 1 ||
            winand_guest_jit_has_image_shadow(guest_entry, code_size, DispatchGuestControlFlow))
            return 0;
        return reject("WUGE publication transaction rejected the translated range");
    } catch (const std::exception& failure) {
        release_shadow();
        std::fprintf(stderr,
            "[WinAnd WUGE] static function translation threw: entry=%p size=%zu error=%s\n",
            guest_entry, code_size, failure.what());
        std::fflush(stderr);
        return -1;
    } catch (...) {
        release_shadow();
        return reject("unknown translation failure");
    }
}

int BIONIC_CALL DispatchStaticGuestCallback(const void* guest_entry,
                                           size_t code_size,
                                           void* argument) noexcept {
    if (!guest_entry || !code_size) return -1;
    auto* entry = winand_guest_jit_call_begin(guest_entry);
    if (!entry) {
        // Test and embedding callers may register a static image range without
        // going through libdl's symbol registry. They still use the same
        // translator, publication registry, and generation lease.
        if (PrepareStaticGuestFunction(guest_entry, code_size) != 0) return -1;
        entry = winand_guest_jit_call_begin(guest_entry);
        if (!entry) return -1;
    }
    using Callback = void (BIONIC_CALL *)(void*);
    struct CallEnd final {
        ~CallEnd() { winand_guest_jit_call_end(); }
    } call_end;
    reinterpret_cast<Callback>(entry)(argument);
    return 0;
}

} // namespace winand::guest
