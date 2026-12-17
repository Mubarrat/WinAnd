#include "winand/guest_segment_base_thunk.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace winand::guest {
namespace {

void emit32(std::vector<uint8_t>& code, uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        code.push_back(static_cast<uint8_t>(value >> shift));
}

bool within_rel32(uint64_t after, uint64_t target, int32_t& displacement) noexcept {
    if (target >= after) {
        const uint64_t distance = target - after;
        if (distance > static_cast<uint64_t>(INT32_MAX)) return false;
        displacement = static_cast<int32_t>(distance);
    } else {
        const uint64_t distance = after - target;
        if (distance > static_cast<uint64_t>(INT32_MAX) + 1) return false;
        displacement = static_cast<int32_t>(-static_cast<int64_t>(distance));
    }
    return true;
}

} // namespace

bool EmitGuestSegmentBasePatch(GuestSegmentBaseOperation operation,
                               uint8_t guest_register,
                               uint8_t operand_width,
                               uint8_t instruction_length,
                               uint64_t guest_site,
                               uint64_t thunk_address,
                               uint32_t anchor_displacement,
                               GuestSegmentBasePatch& result) noexcept {
    result = {};
    const bool reads = operation == GuestSegmentBaseOperation::read_fs ||
        operation == GuestSegmentBaseOperation::read_gs;
    const bool writes = operation == GuestSegmentBaseOperation::write_fs ||
        operation == GuestSegmentBaseOperation::write_gs;
    if ((!reads && !writes) || guest_register >= 16 || guest_register == 4 ||
        (operand_width != 32 && operand_width != 64) || instruction_length < 5 ||
        instruction_length > result.replacement.size() ||
        guest_site > UINT64_MAX - instruction_length || thunk_address > UINT64_MAX - 64)
        return false;

    const unsigned scratch = guest_register == 10 ? 11 : 10;
    const unsigned low = scratch & 7;
    const uint32_t base_offset =
        (operation == GuestSegmentBaseOperation::read_fs ||
         operation == GuestSegmentBaseOperation::write_fs) ? 0 : 8;
    const uint32_t generation_offset = base_offset + 16;
    std::vector<uint8_t> code;
    code.reserve(result.thunk.size());

    // Preserve guest flags and the 128-byte System V red zone.
    code.insert(code.end(), {0x48, 0x8d, 0x64, 0x24, 0x80,
                             0x41, static_cast<uint8_t>(0x50 + low), 0x9c});
    // Windows TEB anchor -> GuestThreadState*.
    code.insert(code.end(), {0x65, 0x4c, 0x8b,
        static_cast<uint8_t>((low << 3) | 4), 0x25});
    result.anchor_fixup = static_cast<uint8_t>(code.size());
    emit32(code, anchor_displacement);

    if (reads) {
        // scratch = state->guest_{fs,gs}_base; destination = scratch.
        code.insert(code.end(), {0x4d, 0x8b,
            static_cast<uint8_t>(0x80 | (low << 3) | low)});
        emit32(code, base_offset);
        const uint8_t rex = static_cast<uint8_t>(0x40 |
            (operand_width == 64 ? 0x08 : 0) |
            ((scratch >> 3) << 2) | (guest_register >> 3));
        code.insert(code.end(), {rex, 0x89, static_cast<uint8_t>(0xc0 |
            (low << 3) | (guest_register & 7))});
    } else {
        // Store the source register. A 32-bit write zero-extends the base.
        const uint8_t rex = static_cast<uint8_t>(0x41 |
            (operand_width == 64 ? 0x08 : 0) |
            ((guest_register >> 3) << 2));
        code.insert(code.end(), {rex, 0x89, static_cast<uint8_t>(0x80 |
            ((guest_register & 7) << 3) | low)});
        emit32(code, base_offset);
        if (operand_width == 32) {
            code.insert(code.end(), {0x41, 0xc7,
                static_cast<uint8_t>(0x80 | low)});
            emit32(code, base_offset + 4);
            emit32(code, 0);
        }
        // Segment-base generations are per guest thread and owned by that
        // thread while this instruction executes.
        code.insert(code.end(), {0x49, 0xff,
            static_cast<uint8_t>(0x80 | low)});
        emit32(code, generation_offset);
    }

    code.insert(code.end(), {0x9d, 0x41, static_cast<uint8_t>(0x58 + low),
        0x48, 0x8d, 0xa4, 0x24, 0x80, 0, 0, 0, 0xe9});
    const size_t thunk_branch = code.size();
    emit32(code, 0);
    if (code.size() > result.thunk.size()) return false;
    int32_t thunk_displacement = 0;
    if (!within_rel32(thunk_address + code.size(),
                      guest_site + instruction_length, thunk_displacement))
        return false;
    std::memcpy(code.data() + thunk_branch, &thunk_displacement,
                sizeof(thunk_displacement));

    int32_t site_displacement = 0;
    if (!within_rel32(guest_site + 5, thunk_address, site_displacement)) return false;
    result.replacement.fill(0x90);
    result.replacement[0] = 0xe9;
    std::memcpy(result.replacement.data() + 1, &site_displacement,
                sizeof(site_displacement));
    std::copy(code.begin(), code.end(), result.thunk.begin());
    result.replacement_size = instruction_length;
    result.thunk_size = static_cast<uint8_t>(code.size());
    return true;
}

} // namespace winand::guest
