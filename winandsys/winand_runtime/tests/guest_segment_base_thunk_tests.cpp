#include "winand/guest_segment_base_thunk.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace {

void require(bool value) {
    if (!value) throw std::runtime_error("guest segment-base thunk test failed");
}

int32_t displacement(const uint8_t* bytes) {
    int32_t value = 0;
    std::memcpy(&value, bytes, sizeof(value));
    return value;
}

void check(winand::guest::GuestSegmentBaseOperation operation,
           uint8_t reg, uint8_t width, uint8_t length,
           uint64_t site, uint64_t thunk, uint32_t anchor) {
    winand::guest::GuestSegmentBasePatch patch{};
    require(winand::guest::EmitGuestSegmentBasePatch(
        operation, reg, width, length, site, thunk, anchor, patch));
    require(patch.replacement_size == length && patch.thunk_size <= patch.thunk.size());
    require(patch.replacement[0] == 0xe9);
    require(std::all_of(patch.replacement.begin() + 5,
        patch.replacement.begin() + length,
        [](uint8_t byte) { return byte == 0x90; }));
    require(site + 5 + displacement(patch.replacement.data() + 1) == thunk);
    require(patch.anchor_fixup + sizeof(uint32_t) <= patch.thunk_size);
    uint32_t emitted_anchor = 1;
    std::memcpy(&emitted_anchor, patch.thunk.data() + patch.anchor_fixup,
                sizeof(emitted_anchor));
    require(emitted_anchor == anchor);
    const auto continuation = site + length;
    const auto jump = patch.thunk_size - 4;
    require(patch.thunk[jump - 1] == 0xe9);
    require(thunk + patch.thunk_size + displacement(patch.thunk.data() + jump) ==
            continuation);
}

} // namespace

int main() {
    using winand::guest::GuestSegmentBaseOperation;
    check(GuestSegmentBaseOperation::read_fs, 0, 64, 5,
          0x100000, 0x101000, 0x1480);
    check(GuestSegmentBaseOperation::write_fs, 15, 32, 9,
          0x200000, 0x201000, 0x1498);
    check(GuestSegmentBaseOperation::read_gs, 9, 64, 7,
          0x300000, 0x301000, 0x1488);
    check(GuestSegmentBaseOperation::write_gs, 1, 32, 15,
          0x400000, 0x401000, 0x14a0);

    winand::guest::GuestSegmentBasePatch patch{};
    require(!winand::guest::EmitGuestSegmentBasePatch(
        GuestSegmentBaseOperation::swap_gs, 0, 64, 5, 0x100000,
        0x101000, 0x1480, patch));
    require(!winand::guest::EmitGuestSegmentBasePatch(
        GuestSegmentBaseOperation::read_fs, 4, 64, 5, 0x100000,
        0x101000, 0x1480, patch));
    require(!winand::guest::EmitGuestSegmentBasePatch(
        GuestSegmentBaseOperation::write_gs, 0, 16, 5, 0x100000,
        0x101000, 0x1480, patch));
    require(!winand::guest::EmitGuestSegmentBasePatch(
        GuestSegmentBaseOperation::read_gs, 0, 64, 4, 0x100000,
        0x101000, 0x1480, patch));
    require(!winand::guest::EmitGuestSegmentBasePatch(
        GuestSegmentBaseOperation::read_gs, 0, 64, 5,
        std::numeric_limits<uint64_t>::max() - 2, 0x101000, 0x1480, patch));
    require(!winand::guest::EmitGuestSegmentBasePatch(
        GuestSegmentBaseOperation::read_gs, 0, 64, 5, 0x100000,
        0x9000000000ULL, 0x1480, patch));
}
