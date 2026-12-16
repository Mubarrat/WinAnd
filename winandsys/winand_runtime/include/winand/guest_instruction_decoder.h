#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace winand::guest {

enum class SegmentRegister : uint8_t { fs, gs };

struct SegmentMemoryAccess {
    SegmentRegister segment;
    uint8_t operand_index;
    bool reads;
    bool writes;
    uint16_t size_bits;
    bool absolute_address;
    int64_t displacement;
    uint8_t displacement_offset;
    uint8_t displacement_size;
    uint8_t segment_prefix_offset;
};

struct PcRelativeReference {
    uint8_t displacement_offset = 0;
    uint8_t displacement_size = 0;
    uint64_t target = 0;
    bool control_flow = false;
};

struct DecodedInstruction {
    static constexpr size_t kMaximumLength = 15;

    uint64_t guest_address = 0;
    uint8_t length = 0;
    std::array<uint8_t, kMaximumLength> bytes{};
    bool is_syscall = false;
    bool is_ud2 = false;
    bool is_call = false;
    bool is_conditional_branch = false;
    bool is_unconditional_branch = false;
    bool is_indirect_branch = false;
    bool is_return = false;
    // Instructions that read or change the host FS/GS base directly must not
    // pass through as ordinary guest code on Windows.
    bool is_segment_base_instruction = false;
    std::vector<SegmentMemoryAccess> segment_accesses;
    std::vector<PcRelativeReference> pc_relative_references;
    std::optional<uint64_t> direct_control_flow_target;
};

class DecodeError final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Decodes a complete contiguous x86-64 instruction stream. Invalid or
// truncated instructions fail with their guest address; no byte scanning or
// best-effort resynchronization is performed.
std::vector<DecodedInstruction> DecodeGuestCode(std::span<const uint8_t> bytes,
                                                uint64_t guest_base);

// Decode one complete instruction record. Rejects a byte span that contains
// zero or multiple instructions; useful for validating externally supplied
// translation-site metadata against its original instruction bytes.
DecodedInstruction DecodeGuestInstruction(std::span<const uint8_t> bytes,
                                           uint64_t guest_address);

} // namespace winand::guest
