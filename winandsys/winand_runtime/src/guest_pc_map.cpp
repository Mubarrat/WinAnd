#include "winand/guest_pc_map.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <utility>

namespace winand::guest {
namespace {

bool overflows(uint64_t begin, uint64_t size) {
    return size > std::numeric_limits<uint64_t>::max() - begin;
}

} // namespace

GuestPcMap::GuestPcMap(std::vector<GuestPcMapping> mappings)
    : mappings_(std::move(mappings)) {
    for (const auto& mapping : mappings_) {
        if (!mapping.translated_size || !mapping.guest_size ||
            overflows(mapping.translated_begin, mapping.translated_size) ||
            overflows(mapping.guest_begin, mapping.guest_size)) {
            throw std::invalid_argument("invalid guest PC mapping extent");
        }
        if (mapping.kind != GuestPcMappingKind::kLinear &&
            mapping.kind != GuestPcMappingKind::kExpandedInstruction) {
            throw std::invalid_argument("unknown guest PC mapping kind");
        }
        if (mapping.kind == GuestPcMappingKind::kLinear &&
            mapping.translated_size != mapping.guest_size) {
            throw std::invalid_argument("linear guest PC mapping sizes differ");
        }
    }

    std::sort(mappings_.begin(), mappings_.end(), [](const auto& left, const auto& right) {
        return left.translated_begin < right.translated_begin;
    });
    for (std::size_t index = 1; index < mappings_.size(); ++index) {
        const auto& previous = mappings_[index - 1];
        if (mappings_[index].translated_begin < previous.translated_begin +
                previous.translated_size) {
            throw std::invalid_argument("overlapping translated PC mappings");
        }
    }
}

std::optional<GuestPcLocation> GuestPcMap::Lookup(uint64_t translated_pc) const noexcept {
    const auto after = std::upper_bound(mappings_.begin(), mappings_.end(), translated_pc,
        [](uint64_t address, const GuestPcMapping& mapping) {
            return address < mapping.translated_begin;
        });
    if (after == mappings_.begin()) return std::nullopt;
    const auto& mapping = *std::prev(after);
    if (translated_pc - mapping.translated_begin >= mapping.translated_size)
        return std::nullopt;

    const uint64_t translated_offset = translated_pc - mapping.translated_begin;
    const uint64_t guest_pc = mapping.kind == GuestPcMappingKind::kLinear
        ? mapping.guest_begin + translated_offset
        : mapping.guest_begin;
    return GuestPcLocation{guest_pc, translated_offset, mapping.kind};
}

} // namespace winand::guest
