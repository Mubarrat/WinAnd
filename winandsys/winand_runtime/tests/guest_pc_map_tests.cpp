#include "winand/guest_pc_map.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {

void require(bool condition) {
    if (!condition) throw std::runtime_error("guest PC map assertion failed");
}

template <typename Callback>
void require_invalid(Callback&& callback) {
    try {
        callback();
    } catch (const std::invalid_argument&) {
        return;
    }
    require(false);
}

void maps_unchanged_offsets_and_expanded_instructions() {
    using namespace winand::guest;
    GuestPcMap map({
        {0x2000, 0x20, 0x1000, 0x20, GuestPcMappingKind::kLinear},
        {0x3000, 0x18, 0x1040, 5, GuestPcMappingKind::kExpandedInstruction},
        {0x3018, 0x08, 0x1045, 0x08, GuestPcMappingKind::kLinear},
    });

    const auto linear = map.Lookup(0x200f);
    require(linear && linear->guest_pc == 0x100f && linear->translated_offset == 0x0f &&
            linear->kind == GuestPcMappingKind::kLinear);

    const auto expanded_start = map.Lookup(0x3000);
    const auto expanded_middle = map.Lookup(0x300d);
    const auto expanded_last = map.Lookup(0x3017);
    require(expanded_start && expanded_start->guest_pc == 0x1040 &&
            expanded_start->translated_offset == 0 &&
            expanded_start->kind == GuestPcMappingKind::kExpandedInstruction);
    require(expanded_middle && expanded_middle->guest_pc == 0x1040 &&
            expanded_middle->translated_offset == 0x0d);
    require(expanded_last && expanded_last->guest_pc == 0x1040 &&
            expanded_last->translated_offset == 0x17);

    const auto after_expansion = map.Lookup(0x3018);
    require(after_expansion && after_expansion->guest_pc == 0x1045 &&
            after_expansion->translated_offset == 0 &&
            after_expansion->kind == GuestPcMappingKind::kLinear);
    require(!map.Lookup(0x2020));
    require(!map.Lookup(0x2fff));
    require(!map.Lookup(0x3020));
}

void sorts_entries_and_rejects_ambiguous_spans() {
    using namespace winand::guest;
    GuestPcMap map({
        {0x1100, 2, 0x5002, 2, GuestPcMappingKind::kLinear},
        {0x1000, 2, 0x5000, 2, GuestPcMappingKind::kLinear},
    });
    require(map.mappings().front().translated_begin == 0x1000);
    require(map.Lookup(0x1001)->guest_pc == 0x5001);

    require_invalid([] {
        GuestPcMap bad({
            {0x1000, 8, 0x2000, 8, GuestPcMappingKind::kLinear},
            {0x1007, 2, 0x3000, 2, GuestPcMappingKind::kLinear},
        });
    });
    require_invalid([] {
        GuestPcMap bad({{0x1000, 0, 0x2000, 1, GuestPcMappingKind::kExpandedInstruction}});
    });
    require_invalid([] {
        GuestPcMap bad({{0x1000, 1, 0x2000, 0, GuestPcMappingKind::kExpandedInstruction}});
    });
    require_invalid([] {
        GuestPcMap bad({{UINT64_MAX - 1, 4, 0x2000, 1,
                         GuestPcMappingKind::kExpandedInstruction}});
    });
    require_invalid([] {
        GuestPcMap bad({{0x1000, 1, UINT64_MAX - 1, 4,
                         GuestPcMappingKind::kExpandedInstruction}});
    });
    require_invalid([] {
        GuestPcMap bad({{0x1000, 3, 0x2000, 2, GuestPcMappingKind::kLinear}});
    });
    require_invalid([] {
        GuestPcMap bad({{0x1000, 1, 0x2000, 1,
                         static_cast<GuestPcMappingKind>(0xff)}});
    });

    GuestPcMap boundary({{UINT64_MAX - 1, 1, UINT64_MAX - 1, 1,
                          GuestPcMappingKind::kLinear}});
    const auto last_address = boundary.Lookup(UINT64_MAX - 1);
    require(last_address && last_address->guest_pc == UINT64_MAX - 1);
    require(!boundary.Lookup(UINT64_MAX));
}

} // namespace

int main() {
    try {
        maps_unchanged_offsets_and_expanded_instructions();
        sorts_entries_and_rejects_ambiguous_spans();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
