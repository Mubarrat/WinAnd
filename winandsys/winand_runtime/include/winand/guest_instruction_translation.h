#pragma once

#include "winand/guest_instruction_decoder.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace winand::guest {

enum class GuestShadowOperation : uint8_t {
    none = 0,
    test_imm32 = 1,
    load_qword = 2,
    store_qword = 3,
    compare_imm8 = 4,
    load_dword = 6,
    store_dword = 7,
    store_imm32 = 8,
    lock_cmpxchg_dword = 9,
    store_imm64 = 10,
    read_guest_fs_base = 11,
    write_guest_fs_base = 12,
    read_guest_gs_base = 13,
    write_guest_gs_base = 14,
    load_zero_extend_word = 15,
    store_word = 16,
    compare_register = 17,
    push_qword = 18,
    gs_addr32_load_qword = 19,
};

enum class GuestInstructionKind : uint8_t {
    ordinary,
    syscall,
    breakpoint,
    segment,
};

// Producer-independent semantic description for one translated segment
// instruction. Preparation and runtime publication consume the same result.
struct GuestShadowInstruction final {
    // Guest source offset and translated shadow offset can differ after code
    // expansion. `site_offset` remains the source offset.
    size_t site_offset = 0;
    size_t shadow_offset = 0;
    uint64_t guest_address = 0;
    uint8_t instruction_length = 0;
    uint8_t replacement_length = 0;
    int32_t displacement = 0;
    uint32_t immediate = 0;
    uint8_t operation = static_cast<uint8_t>(GuestShadowOperation::none);
    uint8_t register_index = 0;
    uint8_t operand_width = 0;
    uint8_t access_width = 0;
    uint8_t base_register = 0xff;
    uint8_t index_register = 0xff;
    uint8_t scale = 1;
    uint8_t address_width_bits = 64;
    bool uses_guest_fs_base = false;
    bool compute_effective_address = false;
};

struct GuestSegmentTranslation final {
    std::vector<uint8_t> replacement;
    std::vector<uint8_t> thunk;
    size_t helper_fixup = 0;
};

struct GuestInstructionSemantics final {
    GuestInstructionKind kind = GuestInstructionKind::ordinary;
    GuestShadowInstruction segment{};
};

// Classifies one decoded FS/GS instruction for the shared guest-state
// translator. Returns false with a diagnostic when its exact semantics are
// unsupported; callers must reject the containing code range.
bool TranslateGuestSegmentInstruction(const DecodedInstruction& instruction,
                                      GuestShadowInstruction& result,
                                      std::string& error);

// Producer-independent classification for every instruction with guest
// execution semantics that differ from the Windows host. A Linux SYSCALL is
// admitted only in its exact two-byte encoding; FS/GS operations use the
// shared segment classifier above.
bool ClassifyGuestInstruction(const DecodedInstruction& instruction,
                              GuestInstructionSemantics& result,
                              std::string& error);

// Emits the length-preserving site replacement and shared guest-state thunk
// for one classifier-approved FS/GS instruction. A zero helper address leaves
// the documented TLS API lookup fixup at helper_fixup for prepared artifacts.
bool EmitGuestSegmentInstruction(const GuestShadowInstruction& instruction,
                                 uintptr_t site_address, uintptr_t thunk_address,
                                 uintptr_t helper_address,
                                 GuestSegmentTranslation& result,
                                 std::string& error);

// Emits an instruction's host representation. Ordinary instructions and the
// one-byte INT3 instruction retain their bytes, Linux SYSCALL becomes the
// registered UD2 gateway trap, and segment operations use the common thunk.
bool EmitGuestInstruction(const DecodedInstruction& decoded,
                          const GuestInstructionSemantics& semantics,
                          uintptr_t site_address, uintptr_t thunk_address,
                          uintptr_t helper_address,
                          GuestSegmentTranslation& result,
                          std::string& error);

} // namespace winand::guest
