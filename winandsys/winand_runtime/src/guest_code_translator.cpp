#include "winand/guest_code_translator.h"

#include "winand/guest_instruction_decoder.h"
#include "winand/guest_segment_base_thunk.h"
#include "guest_fs_patch.h"
#include "libc/link.h"
#include "libc/sys/mman.h"
#include "libc/tls.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace winand::guest {
namespace {

uint32_t ResolveBionicFsSlot(uint32_t guest_offset) {
    return winand_guest_fs_slot_teb_displacement(guest_offset);
}

void* AllocateShadowNear(uintptr_t guest_address, size_t size,
                         size_t allocation_granularity) noexcept {
    SYSTEM_INFO info{};
    ::GetSystemInfo(&info);
    const auto minimum = reinterpret_cast<uintptr_t>(info.lpMinimumApplicationAddress);
    const auto maximum = reinterpret_cast<uintptr_t>(info.lpMaximumApplicationAddress);
    const uintptr_t lower = guest_address > static_cast<uintptr_t>(INT32_MAX)
        ? (std::max)(minimum, guest_address - static_cast<uintptr_t>(INT32_MAX))
        : minimum;
    const uintptr_t upper = guest_address <= maximum - static_cast<uintptr_t>(INT32_MAX)
        ? (std::min)(maximum, guest_address + static_cast<uintptr_t>(INT32_MAX))
        : maximum;

    auto scan = [&](bool upward) -> void* {
        uintptr_t cursor = guest_address & ~(static_cast<uintptr_t>(allocation_granularity) - 1);
        for (;;) {
            MEMORY_BASIC_INFORMATION region{};
            if (::VirtualQuery(reinterpret_cast<const void*>(cursor), &region,
                               sizeof(region)) != sizeof(region))
                return nullptr;
            const uintptr_t region_begin = reinterpret_cast<uintptr_t>(region.BaseAddress);
            if (region.RegionSize > UINTPTR_MAX - region_begin) return nullptr;
            const uintptr_t region_end = region_begin + region.RegionSize;
            if (region.State == MEM_FREE && region_end >= size) {
                uintptr_t candidate = 0;
                if (upward) {
                    const uintptr_t start = (std::max)(region_begin, lower);
                    if (start <= UINTPTR_MAX - (allocation_granularity - 1)) {
                        candidate = (start + allocation_granularity - 1) &
                            ~(static_cast<uintptr_t>(allocation_granularity) - 1);
                    }
                    if (candidate && candidate <= upper && candidate <= region_end &&
                        size <= region_end - candidate) {
                        if (void* result = ::VirtualAlloc(reinterpret_cast<void*>(candidate),
                                size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
                            return result;
                    }
                } else {
                    const uintptr_t end = (std::min)(region_end, upper);
                    if (end >= size) {
                        candidate = (end - size) &
                            ~(static_cast<uintptr_t>(allocation_granularity) - 1);
                        if (candidate >= lower && candidate >= region_begin) {
                            if (void* result = ::VirtualAlloc(
                                    reinterpret_cast<void*>(candidate), size,
                                    MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
                                return result;
                        }
                    }
                }
            }
            if (upward) {
                if (region_end <= cursor || region_end > upper) return nullptr;
                cursor = region_end;
            } else {
                if (region_begin >= cursor || region_begin <= lower) return nullptr;
                cursor = region_begin - 1;
            }
        }
    };

    if (void* result = scan(true)) return result;
    return scan(false);
}

enum class ShadowOperation : uint8_t {
    test_imm32 = 1,
    load_qword = 2,
    store_qword = 3,
    compare_imm8 = 4,
    call_indirect = 5,
    load_dword = 6,
    store_dword = 7,
    store_imm32 = 8,
    lock_cmpxchg_dword = 9,
    store_imm64 = 10,
    read_guest_fs_base = 11,
    write_guest_fs_base = 12,
    read_guest_gs_base = 13,
    write_guest_gs_base = 14
};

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
    bool registered = false;
};

std::mutex thunk_mutex;
std::vector<std::unique_ptr<ThunkBlock>> thunk_blocks;
std::unordered_map<uintptr_t, ThunkSlot> thunk_slots;
constexpr size_t kThunkBlockSize = 64 * 1024;
constexpr size_t kThunkSlotSize = 64;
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

bool acquire_thunk_slot(uintptr_t site, ThunkSlot*& result) {
    std::lock_guard lock(thunk_mutex);
    if (const auto found = thunk_slots.find(site); found != thunk_slots.end()) {
        result = &found->second;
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
        selected, selected->writable + offset, selected->executable + offset, false});
    if (!inserted) return false;
    result = &entry->second;
    return true;
}

void emit32(std::vector<uint8_t>& code, uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        code.push_back(static_cast<uint8_t>(value >> shift));
}

void emit_lea_sum(std::vector<uint8_t>& code, unsigned destination,
                  unsigned index, unsigned scale) {
    if (destination >= 16 || index >= 16 ||
        (scale != 1 && scale != 2 && scale != 4 && scale != 8))
        throw std::runtime_error("invalid guest effective-address registers");
    const uint8_t rex = static_cast<uint8_t>(0x48 | ((destination >> 3) << 2) |
        ((index >> 3) << 1) | (destination >> 3));
    code.insert(code.end(), {rex, 0x8d,
        static_cast<uint8_t>(((destination & 7) << 3) | 4),
        static_cast<uint8_t>((std::countr_zero(scale) << 6) |
            ((index & 7) << 3) | (destination & 7))});
}

void emit_lea_displacement(std::vector<uint8_t>& code, unsigned destination,
                           int32_t displacement) {
    if (!displacement) return;
    const uint8_t rex = static_cast<uint8_t>(0x48 | ((destination >> 3) << 2) |
        (destination >> 3));
    code.insert(code.end(), {rex, 0x8d,
        static_cast<uint8_t>(0x80 | ((destination & 7) << 3) | (destination & 7))});
    emit32(code, static_cast<uint32_t>(displacement));
}

bool make_segment_memory_thunk(const DynamicShadowInstruction& shadow, uintptr_t site,
                               uintptr_t thunk, uint32_t anchor_displacement,
                               std::vector<uint8_t>& code) {
    const auto operation = static_cast<ShadowOperation>(shadow.operation);
    if (operation == ShadowOperation::read_guest_fs_base ||
        operation == ShadowOperation::write_guest_fs_base ||
        operation == ShadowOperation::read_guest_gs_base ||
        operation == ShadowOperation::write_guest_gs_base)
        return false;
    if (operation == ShadowOperation::call_indirect) {
        // The original call leaves R11 untouched at callee entry, so preserve
        // it while resolving the target. Store the target below the return
        // slot, restore R11, then tail-jump through memory with the original
        // guest return PC at the exact stack position produced by CALL.
        code.insert(code.end(), {0xff, 0x35});
        const size_t return_literal_displacement = code.size();
        emit32(code, 0);
        code.insert(code.end(), {0x41, 0x53, 0x65, 0x4c, 0x8b, 0x1c, 0x25});
        emit32(code, anchor_displacement);
        code.insert(code.end(), {0x4d, 0x8b, 0x5b, 0x08,
            0x4d, 0x8b, 0x9b});
        emit32(code, static_cast<uint32_t>(shadow.displacement));
        code.insert(code.end(), {0x4c, 0x89, 0x5c, 0x24, 0xf8,
            0x41, 0x5b, 0xff, 0x64, 0x24, 0xf0});
        const auto return_literal_offset = code.size();
        const uint64_t return_pc = site + shadow.instruction_length;
        const int64_t literal_displacement = static_cast<int64_t>(return_literal_offset) -
            static_cast<int64_t>(return_literal_displacement + sizeof(int32_t));
        if (literal_displacement < INT32_MIN || literal_displacement > INT32_MAX)
            return false;
        const auto literal_disp32 = static_cast<int32_t>(literal_displacement);
        std::memcpy(code.data() + return_literal_displacement, &literal_disp32,
                    sizeof(literal_disp32));
        const auto immediate_offset = code.size();
        code.resize(code.size() + sizeof(return_pc));
        std::memcpy(code.data() + immediate_offset, &return_pc, sizeof(return_pc));
        return code.size() <= kThunkSlotSize;
    }
    constexpr std::array<unsigned, 7> scratch_candidates{10, 11, 0, 1, 2, 8, 9};
    unsigned scratch = 16;
    for (const auto candidate : scratch_candidates) {
        if (candidate == shadow.register_index || candidate == shadow.base_register ||
            candidate == shadow.index_register) continue;
        scratch = candidate;
        break;
    }
    if (scratch == 16) return false;
    const unsigned low = scratch & 7;
    const unsigned high = scratch >> 3;

    // Save only a call-clobbered scratch register and keep the SysV red zone
    // intact. LEA and the stack operations preserve the guest flags.
    code.insert(code.end(), {0x48, 0x8d, 0x64, 0x24, 0x80});
    code.insert(code.end(), {0x41, static_cast<uint8_t>(0x50 + low)});
    // mov scratch, gs:[anchor] (a validated Windows TEB inline TLS slot).
    code.insert(code.end(), {0x65, static_cast<uint8_t>(0x48 | (high << 2)), 0x8b,
        static_cast<uint8_t>((low << 3) | 4), 0x25});
    emit32(code, anchor_displacement);
    // GuestThreadState* -> the selected guest segment base.
    code.insert(code.end(), {static_cast<uint8_t>(0x48 | (high << 2) | high), 0x8b,
        static_cast<uint8_t>(0x40 | (low << 3) | low),
        static_cast<uint8_t>(shadow.uses_guest_fs_base ? 0 : 8)});

    if (shadow.compute_effective_address) {
        if (shadow.index_register != 0xff) {
            if (shadow.index_register == 4) return false;
            emit_lea_sum(code, scratch, shadow.index_register, shadow.scale);
        }
        if (shadow.base_register != 0xff) {
            emit_lea_sum(code, scratch, shadow.base_register, 1);
            // RSP was lowered by 128 bytes and the scratch register was pushed.
            // Reconstruct its pre-thunk value when it participates in the EA.
            if (shadow.base_register == 4)
                emit_lea_displacement(code, scratch, 136);
        }
        emit_lea_displacement(code, scratch, shadow.displacement);
    }

    const int32_t memory_displacement = shadow.compute_effective_address
        ? 0 : shadow.displacement;
    if (operation == ShadowOperation::test_imm32) {
        code.insert(code.end(), {0x41, 0xf7, static_cast<uint8_t>(0x80 | low)});
        emit32(code, static_cast<uint32_t>(memory_displacement));
        emit32(code, shadow.immediate);
    } else if (operation == ShadowOperation::compare_imm8) {
        code.insert(code.end(), {0x41, 0x83, static_cast<uint8_t>(0xb8 | low)});
        emit32(code, static_cast<uint32_t>(shadow.displacement));
        code.push_back(static_cast<uint8_t>(shadow.immediate));
    } else if (operation == ShadowOperation::store_imm32 ||
               operation == ShadowOperation::store_imm64) {
        const uint8_t rex = operation == ShadowOperation::store_imm64 ? 0x49 : 0x41;
        code.insert(code.end(), {rex, 0xc7, static_cast<uint8_t>(0x80 | low)});
        emit32(code, static_cast<uint32_t>(memory_displacement));
        emit32(code, shadow.immediate);
    } else if (operation == ShadowOperation::lock_cmpxchg_dword) {
        const unsigned source = shadow.register_index;
        const unsigned source_low = source & 7;
        const unsigned source_high = source >> 3;
        code.insert(code.end(), {0xf0,
            static_cast<uint8_t>(0x40 | (source_high << 2) | high),
            0x0f, 0xb1,
            static_cast<uint8_t>(0x80 | (source_low << 3) | low)});
        emit32(code, static_cast<uint32_t>(memory_displacement));
    } else if (operation == ShadowOperation::load_qword ||
               operation == ShadowOperation::load_dword) {
        const unsigned destination = shadow.register_index;
        const unsigned destination_low = destination & 7;
        const unsigned destination_high = destination >> 3;
        const uint8_t rex_w = operation == ShadowOperation::load_qword ? 0x08 : 0;
        code.push_back(static_cast<uint8_t>(0x40 | rex_w |
            (destination_high << 2) | high));
        code.push_back(0x8b);
        code.push_back(static_cast<uint8_t>(0x80 | (destination_low << 3) | low));
        if (low == 4) code.push_back(0x24);
        emit32(code, static_cast<uint32_t>(memory_displacement));
    } else if (operation == ShadowOperation::store_qword ||
               operation == ShadowOperation::store_dword) {
        const unsigned source = shadow.register_index;
        const unsigned source_low = source & 7;
        const unsigned source_high = source >> 3;
        const uint8_t rex_w = operation == ShadowOperation::store_qword ? 0x08 : 0;
        code.push_back(static_cast<uint8_t>(0x40 | rex_w | (source_high << 2) | high));
        code.push_back(0x89);
        code.push_back(static_cast<uint8_t>(0x80 | (source_low << 3) | low));
        if (low == 4) code.push_back(0x24);
        emit32(code, static_cast<uint32_t>(memory_displacement));
    } else {
        return false;
    }

    code.insert(code.end(), {0x41, static_cast<uint8_t>(0x58 + low),
        0x48, 0x8d, 0xa4, 0x24, 0x80, 0x00, 0x00, 0x00});
    code.push_back(0xe9);
    const auto jump_displacement_offset = code.size();
    emit32(code, 0);
    int32_t jump_displacement = 0;
    const uintptr_t jump_end = thunk + code.size();
    if (code.size() > kThunkSlotSize ||
        !within_rel32(jump_end, site + shadow.instruction_length, jump_displacement))
        return false;
    std::memcpy(code.data() + jump_displacement_offset, &jump_displacement,
                sizeof(jump_displacement));
    return true;
}

bool publish_shadow_thunk(const DynamicShadowInstruction& shadow,
                          uintptr_t shadow_base, uintptr_t guest_base,
                          std::vector<uint8_t>& output) {
    const uintptr_t site = shadow_base + shadow.site_offset;
    ThunkSlot* slot = nullptr;
    if (!acquire_thunk_slot(site, slot)) return false;
    if (!winand_guest_thread_state_current() || !winand_guest_thread_anchor_fast_path())
        return false;
    const auto index = winand_guest_thread_anchor_index();
    const uint64_t anchor = static_cast<uint64_t>(winand::elf::kGuestThreadAnchorTebBase) +
        static_cast<uint64_t>(index) * sizeof(uintptr_t);
    if (index >= 64 || anchor > INT32_MAX) return false;

    std::vector<uint8_t> code;
    std::array<uint8_t, 15> replacement{};
    size_t replacement_size = 0;
    const auto operation = static_cast<ShadowOperation>(shadow.operation);
    if (operation == ShadowOperation::read_guest_fs_base ||
        operation == ShadowOperation::write_guest_fs_base ||
        operation == ShadowOperation::read_guest_gs_base ||
        operation == ShadowOperation::write_guest_gs_base) {
        GuestSegmentBaseOperation guest_operation = GuestSegmentBaseOperation::none;
        switch (operation) {
            case ShadowOperation::read_guest_fs_base:
                guest_operation = GuestSegmentBaseOperation::read_fs; break;
            case ShadowOperation::write_guest_fs_base:
                guest_operation = GuestSegmentBaseOperation::write_fs; break;
            case ShadowOperation::read_guest_gs_base:
                guest_operation = GuestSegmentBaseOperation::read_gs; break;
            case ShadowOperation::write_guest_gs_base:
                guest_operation = GuestSegmentBaseOperation::write_gs; break;
            default: return false;
        }
        GuestSegmentBasePatch patch{};
        if (!EmitGuestSegmentBasePatch(guest_operation, shadow.register_index,
                shadow.operand_width, static_cast<uint8_t>(shadow.instruction_length),
                site, reinterpret_cast<uintptr_t>(slot->executable),
                static_cast<uint32_t>(anchor), patch))
            return false;
        code.assign(patch.thunk.begin(), patch.thunk.begin() + patch.thunk_size);
        replacement = patch.replacement;
        replacement_size = patch.replacement_size;
    } else {
        if (!make_segment_memory_thunk(shadow, site,
                reinterpret_cast<uintptr_t>(slot->executable),
                static_cast<uint32_t>(anchor), code))
            return false;
    }
    std::memset(slot->writable, 0x90, kThunkSlotSize);
    std::memcpy(slot->writable, code.data(), code.size());
    if (!::FlushInstructionCache(::GetCurrentProcess(), slot->executable, code.size()))
        return false;

    int32_t branch = 0;
    if (replacement_size == 0 &&
        !within_rel32(site + 5, reinterpret_cast<uintptr_t>(slot->executable), branch))
        return false;
    if (!slot->registered) {
        if (winand_register_guest_thunk_range(
                slot->executable, code.size(), guest_base + shadow.site_offset) != 0)
            return false;
        slot->registered = true;
    }
    if (replacement_size) {
        std::copy_n(replacement.begin(), replacement_size,
                    output.begin() + static_cast<std::ptrdiff_t>(shadow.site_offset));
    } else {
        output[shadow.site_offset] = 0xe9;
        std::memcpy(output.data() + shadow.site_offset + 1, &branch, sizeof(branch));
    }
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
        uint64_t guest_base, uint64_t shadow_base) {
    if (guest_base == shadow_base) return true;
    for (const auto& instruction : instructions) {
        const auto instruction_offset = instruction.guest_address - guest_base;
        for (const auto& reference : instruction.pc_relative_references) {
            uint64_t target = reference.target;
            if (target >= guest_base && target - guest_base < output.size()) {
                const auto target_offset = target - guest_base;
                if (target_offset > UINT64_MAX - shadow_base) return false;
                target = shadow_base + target_offset;
            }
            if (instruction_offset > UINT64_MAX - shadow_base) return false;
            const uint64_t shadow_pc = shadow_base + instruction_offset;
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

            const auto offset = static_cast<size_t>(instruction_offset) +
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

    const auto decoded = DecodeGuestCode(code, guest_base);
    ValidateGuestControlFlowTargets(decoded, guest_base, code.size());
    DynamicTranslation result;
    result.bytes.assign(code.begin(), code.end());
    if (!RelocatePcRelativeReferences(result.bytes, decoded, guest_base, shadow_base))
        throw std::runtime_error("dynamic PC-relative reference is out of shadow range");

    for (const auto& instruction : decoded) {
        const size_t offset = static_cast<size_t>(instruction.guest_address - guest_base);
        if (instruction.is_segment_base_instruction) {
            if (instruction.segment_base_operation ==
                GuestSegmentBaseOperation::swap_gs)
                throw std::runtime_error("guest SWAPGS has no user-mode WUGE semantics");
            if (instruction.length < 5)
                throw std::runtime_error(
                    "guest segment-base instruction is too short for a shadow branch");
            if (instruction.segment_base_register == 4)
                throw std::runtime_error(
                    "guest segment-base instruction using RSP is unsupported");
            if (instruction.segment_base_width != 32 &&
                instruction.segment_base_width != 64)
                throw std::runtime_error("invalid guest segment-base operand width");

            DynamicShadowInstruction shadow{};
            shadow.site_offset = offset;
            shadow.instruction_length = instruction.length;
            shadow.register_index = instruction.segment_base_register;
            shadow.operand_width = instruction.segment_base_width;
            switch (instruction.segment_base_operation) {
                case GuestSegmentBaseOperation::read_fs:
                    shadow.operation = static_cast<uint8_t>(
                        ShadowOperation::read_guest_fs_base);
                    break;
                case GuestSegmentBaseOperation::write_fs:
                    shadow.operation = static_cast<uint8_t>(
                        ShadowOperation::write_guest_fs_base);
                    break;
                case GuestSegmentBaseOperation::read_gs:
                    shadow.operation = static_cast<uint8_t>(
                        ShadowOperation::read_guest_gs_base);
                    break;
                case GuestSegmentBaseOperation::write_gs:
                    shadow.operation = static_cast<uint8_t>(
                        ShadowOperation::write_guest_gs_base);
                    break;
                default:
                    throw std::runtime_error(
                        "unsupported dynamic guest segment-base instruction");
            }
            result.shadow_instructions.push_back(shadow);
            result.bytes[offset] = 0xe9;
            std::fill(result.bytes.begin() + offset + 1,
                      result.bytes.begin() + offset + instruction.length, 0x90);
            continue;
        }
        if (instruction.is_syscall) {
            if (instruction.length != 2 || instruction.bytes[0] != 0x0f ||
                instruction.bytes[1] != 0x05)
                throw std::runtime_error("prefixed dynamic guest SYSCALL is unsupported");
            result.bytes[offset + 1] = 0x0b;
            result.syscall_sites.push_back(offset);
            continue;
        }
        if (instruction.segment_accesses.empty()) continue;
        if (instruction.segment_accesses.size() != 1)
            throw std::runtime_error("unsupported dynamic guest FS/GS access");
        const auto& access = instruction.segment_accesses.front();
        if (access.segment == SegmentRegister::gs) {
            const auto& bytes = instruction.bytes;
            DynamicShadowInstruction shadow{};
            shadow.site_offset = offset;
            shadow.instruction_length = instruction.length;
            if (access.instruction_pointer_relative || access.address_width_bits != 64 ||
                (access.displacement_size != 0 && access.displacement_size != 1 &&
                 access.displacement_size != sizeof(int32_t)) ||
                access.segment_prefix_offset != 0 || instruction.length < 5 ||
                access.displacement < INT32_MIN || access.displacement > INT32_MAX)
                throw std::runtime_error("unsupported dynamic guest GS address form");

            if (access.plain_move && access.data_register != 4 &&
                access.data_register_size_bits == access.size_bits &&
                (access.size_bits == 32 || access.size_bits == 64) &&
                access.reads != access.writes &&
                (access.index_register == 0xff || access.index_register != 4) &&
                access.scale &&
                (access.scale == 1 || access.scale == 2 || access.scale == 4 ||
                 access.scale == 8)) {
                shadow.operation = static_cast<uint8_t>(access.reads
                    ? (access.size_bits == 64 ? ShadowOperation::load_qword
                                              : ShadowOperation::load_dword)
                    : (access.size_bits == 64 ? ShadowOperation::store_qword
                                              : ShadowOperation::store_dword));
                shadow.register_index = access.data_register;
                shadow.base_register = access.base_register;
                shadow.index_register = access.index_register;
                shadow.scale = access.scale;
                shadow.displacement = static_cast<int32_t>(access.displacement);
                shadow.compute_effective_address = true;
            } else if (instruction.length == 12 && bytes[0] == 0x65 && bytes[1] == 0xf7 &&
                bytes[2] == 0x04 && bytes[3] == 0x25 && access.reads && !access.writes &&
                access.size_bits == 32) {
                if (!access.absolute_address || access.displacement_size != sizeof(int32_t))
                    throw std::runtime_error("unsupported dynamic guest GS TEST address form");
                shadow.displacement = static_cast<int32_t>(access.displacement);
                shadow.operation = static_cast<uint8_t>(ShadowOperation::test_imm32);
                std::memcpy(&shadow.immediate, bytes.data() + 8, sizeof(shadow.immediate));
            } else if (instruction.length == 12 && bytes[0] == 0x65 && bytes[1] == 0xc7 &&
                bytes[2] == 0x04 && bytes[3] == 0x25 && !access.reads && access.writes &&
                access.size_bits == 32) {
                if (!access.absolute_address || access.displacement_size != sizeof(int32_t))
                    throw std::runtime_error("unsupported dynamic guest GS store address form");
                shadow.displacement = static_cast<int32_t>(access.displacement);
                shadow.operation = static_cast<uint8_t>(ShadowOperation::store_imm32);
                std::memcpy(&shadow.immediate, bytes.data() + 8, sizeof(shadow.immediate));
            } else if (instruction.length == 13 && bytes[0] == 0x65 && bytes[1] == 0x48 &&
                bytes[2] == 0xc7 && bytes[3] == 0x04 && bytes[4] == 0x25 &&
                !access.reads && access.writes && access.size_bits == 64) {
                if (!access.absolute_address || access.displacement_size != sizeof(int32_t))
                    throw std::runtime_error("unsupported dynamic guest GS store address form");
                shadow.displacement = static_cast<int32_t>(access.displacement);
                shadow.operation = static_cast<uint8_t>(ShadowOperation::store_imm64);
                std::memcpy(&shadow.immediate, bytes.data() + 9, sizeof(shadow.immediate));
            } else if (instruction.length == 9 && bytes[0] == 0x65 && bytes[1] == 0x83 &&
                bytes[2] == 0x3c && bytes[3] == 0x25 && access.reads && !access.writes &&
                access.size_bits == 32) {
                if (!access.absolute_address || access.displacement_size != sizeof(int32_t))
                    throw std::runtime_error("unsupported dynamic guest GS compare address form");
                shadow.displacement = static_cast<int32_t>(access.displacement);
                shadow.operation = static_cast<uint8_t>(ShadowOperation::compare_imm8);
                shadow.immediate = bytes[8];
            } else if ((instruction.length == 10 || instruction.length == 11) &&
                bytes[0] == 0x65 && bytes[1] == 0xf0) {
                const bool has_rex = instruction.length == 11;
                const uint8_t rex = has_rex ? bytes[2] : 0x40;
                const size_t opcode_index = has_rex ? 3 : 2;
                const size_t modrm_index = opcode_index + 2;
                const size_t sib_index = modrm_index + 1;
                if ((has_rex && (rex < 0x40 || rex > 0x4f || (rex & 0x0b) != 0)) ||
                    bytes[opcode_index] != 0x0f || bytes[opcode_index + 1] != 0xb1 ||
                    (bytes[modrm_index] & 0xc7) != 0x04 || bytes[sib_index] != 0x25 ||
                    !access.reads || access.size_bits != 32)
                    goto unsupported_gs_form;
                if (!access.absolute_address || access.displacement_size != sizeof(int32_t))
                    goto unsupported_gs_form;
                shadow.displacement = static_cast<int32_t>(access.displacement);
                shadow.operation = static_cast<uint8_t>(ShadowOperation::lock_cmpxchg_dword);
                shadow.register_index = static_cast<uint8_t>(
                    ((bytes[modrm_index] >> 3) & 7) | ((rex & 4) << 1));
            } else if (instruction.length == 8 && bytes[0] == 0x65 && bytes[1] == 0xff &&
                bytes[2] == 0x14 && bytes[3] == 0x25 && access.reads && !access.writes &&
                access.size_bits == 64) {
                if (!access.absolute_address || access.displacement_size != sizeof(int32_t))
                    throw std::runtime_error("unsupported dynamic guest GS call address form");
                shadow.displacement = static_cast<int32_t>(access.displacement);
                shadow.operation = static_cast<uint8_t>(ShadowOperation::call_indirect);
            } else if ((instruction.length == 8 || instruction.length == 9) &&
                bytes[0] == 0x65 && access.reads != access.writes &&
                (access.size_bits == 32 || access.size_bits == 64)) {
                const bool has_rex = instruction.length == 9;
                const size_t opcode_index = has_rex ? 2 : 1;
                const size_t modrm_index = opcode_index + 1;
                const size_t sib_index = modrm_index + 1;
                const size_t disp_index = sib_index + 1;
                const uint8_t rex = has_rex ? bytes[1] : 0x40;
                const uint8_t opcode = bytes[opcode_index];
                if ((has_rex && (rex < 0x40 || rex > 0x4f || (rex & 0x03) != 0)) ||
                    ((rex & 0x08) != 0) != (access.size_bits == 64) ||
                    (opcode != 0x8b && opcode != 0x89) ||
                    (bytes[modrm_index] & 0xc7) != 0x04 ||
                    bytes[sib_index] != 0x25 || disp_index + sizeof(int32_t) != instruction.length ||
                    (opcode == 0x8b) != access.reads)
                    goto unsupported_gs_form;
                if (!access.absolute_address || access.displacement_size != sizeof(int32_t))
                    goto unsupported_gs_form;
                shadow.displacement = static_cast<int32_t>(access.displacement);
                const unsigned reg = ((bytes[modrm_index] >> 3) & 7) |
                    ((rex & 4) << 1);
                if (reg == 4)
                    throw std::runtime_error(opcode == 0x8b
                        ? "dynamic GS load cannot target RSP"
                        : "dynamic GS store cannot source RSP");
                const bool qword = access.size_bits == 64;
                shadow.operation = static_cast<uint8_t>(opcode == 0x8b
                    ? (qword ? ShadowOperation::load_qword : ShadowOperation::load_dword)
                    : (qword ? ShadowOperation::store_qword : ShadowOperation::store_dword));
                shadow.register_index = static_cast<uint8_t>(reg);
            } else {
unsupported_gs_form:
                std::ostringstream detail;
                detail << "unsupported dynamic guest GS instruction form at +0x"
                       << std::hex << instruction.guest_address << " (read=" << access.reads
                       << ", write=" << access.writes << ", absolute="
                       << access.absolute_address << ", disp=0x" << access.displacement
                       << ", size=" << std::dec << access.size_bits << ", bytes=";
                for (uint8_t index = 0; index < instruction.length; ++index) {
                    if (index) detail << ' ';
                    detail.width(2);
                    detail.fill('0');
                    detail << std::hex << static_cast<unsigned>(bytes[index]);
                }
                detail << ')';
                throw std::runtime_error(detail.str());
            }

            result.shadow_instructions.push_back(shadow);
            result.bytes[offset] = 0xe9;
            std::fill(result.bytes.begin() + offset + 1,
                      result.bytes.begin() + offset + instruction.length, 0x90);
            continue;
        }
        if (access.segment == SegmentRegister::fs && !access.absolute_address &&
            access.plain_move && access.segment_prefix_offset == 0 &&
            instruction.length >= 5 && !access.instruction_pointer_relative &&
            access.address_width_bits == 64 && access.data_register != 4 &&
            access.data_register_size_bits == access.size_bits &&
            (access.size_bits == 32 || access.size_bits == 64) &&
            access.reads != access.writes &&
            (access.index_register == 0xff || access.index_register != 4) &&
            access.scale &&
            (access.scale == 1 || access.scale == 2 || access.scale == 4 ||
             access.scale == 8) &&
            (access.displacement_size == 0 || access.displacement_size == 1 ||
             access.displacement_size == sizeof(int32_t)) &&
            access.displacement >= INT32_MIN && access.displacement <= INT32_MAX) {
            DynamicShadowInstruction shadow{};
            shadow.site_offset = offset;
            shadow.instruction_length = instruction.length;
            shadow.operation = static_cast<uint8_t>(access.reads
                ? (access.size_bits == 64 ? ShadowOperation::load_qword
                                          : ShadowOperation::load_dword)
                : (access.size_bits == 64 ? ShadowOperation::store_qword
                                          : ShadowOperation::store_dword));
            shadow.register_index = access.data_register;
            shadow.base_register = access.base_register;
            shadow.index_register = access.index_register;
            shadow.scale = access.scale;
            shadow.displacement = static_cast<int32_t>(access.displacement);
            shadow.uses_guest_fs_base = true;
            shadow.compute_effective_address = true;
            result.shadow_instructions.push_back(shadow);
            result.bytes[offset] = 0xe9;
            std::fill(result.bytes.begin() + offset + 1,
                      result.bytes.begin() + offset + instruction.length, 0x90);
            continue;
        }
        if (access.segment != SegmentRegister::fs || !access.reads || access.writes ||
            !access.absolute_address || access.displacement_size != sizeof(uint32_t) ||
            access.segment_prefix_offset >= instruction.length ||
            access.displacement_offset > instruction.length ||
            instruction.length - access.displacement_offset < sizeof(uint32_t) ||
            access.displacement < 0 || access.size_bits == 0 || access.size_bits > 64) {
            std::ostringstream detail;
            detail << "unsupported dynamic guest segment operation at +0x" << std::hex
                   << instruction.guest_address << " (segment="
                   << (access.segment == SegmentRegister::fs ? "FS" : "GS")
                   << ", read=" << access.reads << ", write=" << access.writes
                   << ", absolute=" << access.absolute_address << ", disp=0x"
                   << access.displacement << ", disp_size="
                   << std::dec << static_cast<unsigned>(access.displacement_size)
                   << ", size=" << access.size_bits << ", bytes=";
            for (uint8_t index = 0; index < instruction.length; ++index) {
                if (index) detail << ' ';
                detail.width(2);
                detail.fill('0');
                detail << std::hex << static_cast<unsigned>(instruction.bytes[index]);
            }
            detail << ')';
            throw std::runtime_error(detail.str());
        }

        const uint64_t guest_offset = static_cast<uint64_t>(access.displacement);
        const uint64_t slot_offset = guest_offset & ~uint64_t{7};
        const uint64_t within_slot = guest_offset - slot_offset;
        const uint64_t access_bytes = (access.size_bits + 7) / 8;
        if (slot_offset > 88 || access_bytes > sizeof(uintptr_t) - within_slot)
            throw std::runtime_error("unsupported dynamic guest FS slot range");
        if (!resolve_slot)
            throw std::runtime_error("guest FS slot resolver is unavailable");
        const uint32_t teb_slot_displacement = resolve_slot(static_cast<uint32_t>(slot_offset));
        if (!teb_slot_displacement ||
            teb_slot_displacement > std::numeric_limits<uint32_t>::max() - within_slot)
            throw std::runtime_error("Windows TEB TLS slot is unavailable");
        result.bytes[offset + access.segment_prefix_offset] = 0x65;
        const auto teb_tls_displacement = static_cast<uint32_t>(
            teb_slot_displacement + within_slot);
        for (unsigned index = 0; index < 4; ++index)
            result.bytes[offset + access.displacement_offset + index] =
                static_cast<uint8_t>(teb_tls_displacement >> (index * 8));
        ++result.translated_thread_accesses;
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
                                                     size_t length) noexcept {
    if (!guest_code || !shadow_buffer || !length || length > 16 * 1024 * 1024)
        return -1;
    const auto* source = static_cast<const uint8_t*>(guest_code);
    auto* destination = static_cast<uint8_t*>(shadow_buffer);
    const auto source_address = reinterpret_cast<uintptr_t>(source);
    const auto destination_address = reinterpret_cast<uintptr_t>(destination);
    if (length > (std::numeric_limits<uintptr_t>::max)() - source_address ||
        length > (std::numeric_limits<uintptr_t>::max)() - destination_address ||
        (source_address < destination_address + length &&
         destination_address < source_address + length))
        return -1;
    try {
        const std::vector<uint8_t> snapshot(source, source + length);
        if (std::memcmp(source, snapshot.data(), length) != 0 ||
            std::memcmp(destination, snapshot.data(), length) != 0)
            return -1;
        auto translated = TranslatePublishedGuestCodeImpl(
            std::span<const uint8_t>(snapshot.data(), snapshot.size()),
            ResolveBionicFsSlot, source_address, destination_address);
        for (const auto& shadow : translated.shadow_instructions) {
            if (!publish_shadow_thunk(shadow,
                    reinterpret_cast<uintptr_t>(shadow_buffer),
                    reinterpret_cast<uintptr_t>(guest_code), translated.bytes))
                return -1;
        }
        for (const auto site : translated.syscall_sites) {
            if (winand_guest_jit_record_syscall_site(site) != 0) return -1;
        }
        // The producer must hold its code publication lock while this callback
        // runs. Recheck the immutable source and untouched output before commit.
        if (std::memcmp(source, snapshot.data(), length) != 0 ||
            std::memcmp(destination, snapshot.data(), length) != 0)
            return -1;
        if (!std::equal(translated.bytes.begin(), translated.bytes.end(), snapshot.begin()))
            std::memcpy(destination, translated.bytes.data(), length);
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
                                       size_t length) noexcept {
    return translate_published_guest_code_to_shadow(guest_code, shadow_buffer, length);
}

int BIONIC_CALL DispatchStaticGuestCallback(const void* guest_entry,
                                           size_t code_size,
                                           void* argument) noexcept {
    if (!guest_entry || !code_size || code_size > 1024 * 1024) return -1;
    const auto page_size = [] {
        SYSTEM_INFO info{};
        ::GetSystemInfo(&info);
        return static_cast<size_t>(info.dwPageSize);
    }();
    if (!page_size || code_size > SIZE_MAX - (page_size - 1)) return -1;
    const size_t allocation_size = (code_size + page_size - 1) / page_size * page_size;
    SYSTEM_INFO allocation_info{};
    ::GetSystemInfo(&allocation_info);
    void* shadow = AllocateShadowNear(reinterpret_cast<uintptr_t>(guest_entry),
        allocation_size, allocation_info.dwAllocationGranularity);
    if (!shadow) return -1;
    auto release_shadow = [&] {
        winand_unregister_guest_thunk_range(shadow, code_size);
        ::VirtualFree(shadow, 0, MEM_RELEASE);
    };
    const auto* source = static_cast<const uint8_t*>(guest_entry);
    std::vector<uint8_t> bytes;
    try {
        bytes.assign(source, source + code_size);
        auto translated = TranslatePublishedGuestCode(bytes, ResolveBionicFsSlot,
            reinterpret_cast<uintptr_t>(guest_entry), reinterpret_cast<uintptr_t>(shadow));
        // This adapter has no generation-aware cross-image branch resolver or
        // syscall entry context. Reject those forms rather than executing them.
        if (!translated.syscall_sites.empty() || !translated.shadow_instructions.empty()) {
            release_shadow();
            return -1;
        }
        std::memcpy(shadow, translated.bytes.data(), code_size);
        DWORD previous = 0;
        if (!::VirtualProtect(shadow, allocation_size, PAGE_EXECUTE_READ, &previous) ||
            !::FlushInstructionCache(::GetCurrentProcess(), shadow, code_size) ||
            winand_register_guest_thunk_range(shadow, code_size,
                reinterpret_cast<uintptr_t>(guest_entry)) != 0) {
            release_shadow();
            return -1;
        }
        using Callback = void (BIONIC_CALL *)(void*);
        reinterpret_cast<Callback>(shadow)(argument);
        release_shadow();
        return 0;
    } catch (...) {
        release_shadow();
        return -1;
    }
}

} // namespace winand::guest
