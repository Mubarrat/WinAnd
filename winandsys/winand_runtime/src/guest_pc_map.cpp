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
        const bool continuation =
            mapping.kind == GuestPcMappingKind::kContinuation;
        if (!mapping.translated_size ||
            (!mapping.guest_size && !continuation) ||
            (continuation && mapping.guest_size) ||
            overflows(mapping.translated_begin, mapping.translated_size) ||
            overflows(mapping.guest_begin, mapping.guest_size)) {
            throw std::invalid_argument("invalid guest PC mapping extent");
        }
        if (mapping.kind != GuestPcMappingKind::kLinear &&
            mapping.kind != GuestPcMappingKind::kExpandedInstruction &&
            mapping.kind != GuestPcMappingKind::kContinuation) {
            throw std::invalid_argument("unknown guest PC mapping kind");
        }
        if (mapping.kind == GuestPcMappingKind::kLinear &&
            mapping.translated_size != mapping.guest_size) {
            throw std::invalid_argument("linear guest PC mapping sizes differ");
        }
        const bool has_source_identity = mapping.source_object_id != 0;
        if (has_source_identity != (mapping.source_generation != 0) ||
            (has_source_identity && overflows(mapping.source_backing_offset,
                                                mapping.guest_size)) ||
            (!has_source_identity && mapping.source_backing_offset != 0)) {
            throw std::invalid_argument("invalid guest PC source identity");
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

    // One source byte in a code generation must have one translated
    // interpretation. Cloned or overlapping output mappings are ambiguous
    // for stack walking and fault-PC reconstruction, so reject them.
    std::vector<const GuestPcMapping*> source_mappings;
    source_mappings.reserve(mappings_.size());
    for (const auto& mapping : mappings_) {
        if (mapping.source_object_id && mapping.guest_size)
            source_mappings.push_back(&mapping);
    }
    std::sort(source_mappings.begin(), source_mappings.end(), [](const auto* left,
                                                                  const auto* right) {
        if (left->source_object_id != right->source_object_id)
            return left->source_object_id < right->source_object_id;
        if (left->source_generation != right->source_generation)
            return left->source_generation < right->source_generation;
        return left->source_backing_offset < right->source_backing_offset;
    });
    for (std::size_t index = 1; index < source_mappings.size(); ++index) {
        const auto& previous = *source_mappings[index - 1];
        const auto& current = *source_mappings[index];
        if (previous.source_object_id == current.source_object_id &&
            previous.source_generation == current.source_generation &&
            current.source_backing_offset < previous.source_backing_offset +
                                                previous.guest_size) {
            throw std::invalid_argument("ambiguous guest PC source mappings");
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
    return GuestPcLocation{guest_pc, translated_offset, mapping.kind,
                           mapping.source_object_id, mapping.source_backing_offset,
                           mapping.source_generation};
}

std::optional<GuestPcLocation> GuestPcMap::Lookup(uint64_t translated_pc,
                                                  uint64_t source_object_id,
                                                  uint64_t source_generation) const noexcept {
    const auto location = Lookup(translated_pc);
    if (!location || !source_object_id || !source_generation ||
        location->source_object_id != source_object_id ||
        location->source_generation != source_generation) {
        return std::nullopt;
    }
    return location;
}

} // namespace winand::guest
