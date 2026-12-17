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
           uint64_t site, uint64_t thunk, uintptr_t helper) {
    winand::guest::GuestSegmentBasePatch patch{};
    require(winand::guest::EmitGuestSegmentBasePatch(
        operation, reg, width, length, site, thunk, helper, patch));
    require(patch.replacement_size == length && patch.thunk_size <= patch.thunk.size());
    require(patch.replacement[0] == 0xe9);
    require(std::all_of(patch.replacement.begin() + 5,
        patch.replacement.begin() + length,
        [](uint8_t byte) { return byte == 0x90; }));
    require(site + 5 + displacement(patch.replacement.data() + 1) == thunk);
    require(patch.helper_fixup + sizeof(uintptr_t) <= patch.thunk_size);
    uintptr_t emitted_helper = 0;
    std::memcpy(&emitted_helper, patch.thunk.data() + patch.helper_fixup,
                sizeof(emitted_helper));
    require(emitted_helper == helper);
    const auto continuation = site + length;
    const auto jump = patch.thunk_size - 4;
    require(patch.thunk[jump - 1] == 0xe9);
    require(thunk + patch.thunk_size + displacement(patch.thunk.data() + jump) ==
            continuation);
}

} // namespace

int main() {
    using winand::guest::GuestSegmentBaseOperation;
    std::vector<uint8_t> lookup;
    size_t helper_fixup = 0;
    constexpr uintptr_t helper = 0x00007ff612345678;
    require(winand::guest::EmitGuestThreadStateLookup(
        lookup, helper, 10, helper_fixup));
    require(helper_fixup + sizeof(helper) <= lookup.size());
    uintptr_t emitted_helper = 0;
    std::memcpy(&emitted_helper, lookup.data() + helper_fixup, sizeof(helper));
    require(emitted_helper == helper);

    std::vector<uint8_t> prefixed_lookup(7, 0x90);
    size_t prefixed_fixup = 0;
    require(winand::guest::EmitGuestThreadStateLookup(
        prefixed_lookup, helper, 10, prefixed_fixup));
    require(prefixed_fixup >= 7 &&
            prefixed_fixup + sizeof(helper) <= prefixed_lookup.size());
    emitted_helper = 0;
    std::memcpy(&emitted_helper, prefixed_lookup.data() + prefixed_fixup,
                sizeof(helper));
    require(emitted_helper == helper);
    check(GuestSegmentBaseOperation::read_fs, 0, 64, 5,
          0x100000, 0x101000, helper);
    check(GuestSegmentBaseOperation::write_fs, 15, 32, 9,
          0x200000, 0x201000, helper);
    check(GuestSegmentBaseOperation::read_gs, 9, 64, 7,
          0x300000, 0x301000, helper);
    check(GuestSegmentBaseOperation::write_gs, 1, 32, 15,
          0x400000, 0x401000, helper);

    winand::guest::GuestSegmentBasePatch patch{};
    require(!winand::guest::EmitGuestSegmentBasePatch(
        GuestSegmentBaseOperation::swap_gs, 0, 64, 5, 0x100000,
        0x101000, helper, patch));
    require(!winand::guest::EmitGuestSegmentBasePatch(
        GuestSegmentBaseOperation::read_fs, 4, 64, 5, 0x100000,
        0x101000, helper, patch));
    require(!winand::guest::EmitGuestSegmentBasePatch(
        GuestSegmentBaseOperation::write_gs, 0, 16, 5, 0x100000,
        0x101000, helper, patch));
    require(!winand::guest::EmitGuestSegmentBasePatch(
        GuestSegmentBaseOperation::read_gs, 0, 64, 4, 0x100000,
        0x101000, helper, patch));
    require(!winand::guest::EmitGuestSegmentBasePatch(
        GuestSegmentBaseOperation::read_gs, 0, 64, 5,
        std::numeric_limits<uint64_t>::max() - 2, 0x101000, helper, patch));
    require(!winand::guest::EmitGuestSegmentBasePatch(
        GuestSegmentBaseOperation::read_gs, 0, 64, 5, 0x100000,
        0x9000000000ULL, helper, patch));
}
