#pragma once

#include "winand/guest_instruction_decoder.h"

#include <array>
#include <cstdint>
#include <vector>

namespace winand::guest {

struct GuestSegmentBasePatch final {
    std::array<uint8_t, 15> replacement{};
    std::array<uint8_t, 64> thunk{};
    uint8_t replacement_size = 0;
    uint8_t thunk_size = 0;
    uint8_t anchor_fixup = 0;
};

// Emit the same-length source branch and out-of-line thunk used by both AOT
// preparation and runtime publication. Pass anchor_displacement=0 when
// producing a prepared artifact; bind the returned anchor_fixup at load time.
bool EmitGuestSegmentBasePatch(GuestSegmentBaseOperation operation,
                               uint8_t guest_register,
                               uint8_t operand_width,
                               uint8_t instruction_length,
                               uint64_t guest_site,
                               uint64_t thunk_address,
                               uint32_t anchor_displacement,
                               GuestSegmentBasePatch& result) noexcept;

} // namespace winand::guest
