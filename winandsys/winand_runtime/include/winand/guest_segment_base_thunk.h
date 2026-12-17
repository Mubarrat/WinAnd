#pragma once

#include "winand/guest_instruction_decoder.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace winand::guest {

inline constexpr size_t kGuestTlsThunkStride = 256;

// Emits a Windows-ABI call to the documented GuestThreadState lookup helper.
// The sequence preserves guest flags, all general registers except
// state_register, XMM0-XMM5, and the caller's stack/red zone. A zero helper
// address emits an eight-byte load-time fixup and returns its code offset.
// The offset is relative to the beginning of `code`, including any prefix
// bytes that were already present when the function was called.
bool EmitGuestThreadStateLookup(std::vector<uint8_t>& code,
                                uintptr_t helper_address,
                                uint8_t state_register,
                                size_t& helper_fixup) noexcept;

struct GuestSegmentBasePatch final {
    std::array<uint8_t, 15> replacement{};
    std::array<uint8_t, kGuestTlsThunkStride> thunk{};
    uint8_t replacement_size = 0;
    uint8_t thunk_size = 0;
    uint8_t helper_fixup = 0;
};

// Emit the same-length source branch and out-of-line thunk used by both AOT
// preparation and runtime publication. Pass helper_address=0 when producing
// a prepared artifact; bind the returned helper_fixup at load time.
bool EmitGuestSegmentBasePatch(GuestSegmentBaseOperation operation,
                               uint8_t guest_register,
                               uint8_t operand_width,
                               uint8_t instruction_length,
                               uint64_t guest_site,
                               uint64_t thunk_address,
                               uintptr_t helper_address,
                               GuestSegmentBasePatch& result) noexcept;

} // namespace winand::guest
