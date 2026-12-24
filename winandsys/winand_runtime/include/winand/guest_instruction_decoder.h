#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace winand::guest {

enum class SegmentRegister : uint8_t { fs, gs };
enum class GuestSegmentBaseOperation : uint8_t {
    none,
    read_fs,
    write_fs,
    read_gs,
    write_gs,
    swap_gs
};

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
    uint8_t address_width_bits = 64;
    // Register operands for supported segment-memory forms. 0xff
    // means that the corresponding register is absent.
    uint8_t base_register = 0xff;
    uint8_t index_register = 0xff;
    uint8_t scale = 1;
    bool instruction_pointer_relative = false;
    uint8_t data_register = 0xff;
    uint16_t data_register_size_bits = 0;
    bool plain_move = false;
    bool zero_extend_load = false;
    bool sign_extend_load = false;
    bool data_register_is_high_byte = false;
    bool locked_compare_exchange = false;
};

struct PcRelativeReference {
    uint8_t displacement_offset = 0;
    uint8_t displacement_size = 0;
    uint64_t target = 0;
    bool control_flow = false;
};

struct IndirectControlFlowOperand {
    uint8_t operand_index = 0;
    bool is_memory = false;
    uint8_t register_index = 0xff;
    uint8_t base_register = 0xff;
    uint8_t index_register = 0xff;
    uint8_t scale = 1;
    uint8_t address_width_bits = 64;
    std::optional<SegmentRegister> segment_override;
    int64_t displacement = 0;
    uint8_t displacement_offset = 0;
    uint8_t displacement_size = 0;
    bool instruction_pointer_relative = false;
};

struct DecodedInstruction {
    static constexpr size_t kMaximumLength = 15;

    uint64_t guest_address = 0;
    uint8_t length = 0;
    std::array<uint8_t, kMaximumLength> bytes{};
    bool is_syscall = false;
    bool is_software_interrupt = false;
    // SYSENTER/SYSEXIT/SYSRET must never fall through to the Windows host.
    bool is_guest_system_transition = false;
    bool is_ud2 = false;
    bool is_call = false;
    bool is_far_control_flow = false;
    bool is_conditional_branch = false;
    // LOOP/LOOPE/LOOPNE/JCXZ-family branches use the guest count register,
    // not EFLAGS condition-code nibbles, and are dispatched as one semantic kind.
    bool is_loop_branch = false;
    uint8_t address_width_bits = 64;
    uint8_t opcode = 0;
    bool has_condition_code = false;
    uint8_t condition_code = 0;
    bool is_unconditional_branch = false;
    bool is_indirect_branch = false;
    bool is_return = false;
    // Instructions that read or change the host FS/GS base directly must not
    // pass through as ordinary guest code on Windows.
    bool is_segment_base_instruction = false;
    // Explicit FS/GS selector operands (MOV/PUSH/POP/LFS/LGS) are not guest
    // base operations and must never execute against the Windows host state.
    bool is_host_segment_selector_access = false;
    // FS/GS override prefix is present but no decoded memory operand consumes
    // it, so x86 ignores the prefix and the original instruction is equivalent.
    bool has_ignored_fs_gs_override = false;
    GuestSegmentBaseOperation segment_base_operation = GuestSegmentBaseOperation::none;
    uint8_t segment_base_register = 0;
    uint8_t segment_base_width = 0;
    std::vector<SegmentMemoryAccess> segment_accesses;
    std::vector<PcRelativeReference> pc_relative_references;
    std::optional<uint64_t> direct_control_flow_target;
    std::optional<IndirectControlFlowOperand> indirect_control_flow_operand;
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

// Validate that every direct control-flow target stays inside this decoded
// range and lands on an instruction boundary. When external transfers are
// allowed, CALL/JMP/Jcc targets may cross the range and must be resolved by
// the generation-aware runtime dispatcher before execution.
void ValidateGuestControlFlowTargets(
    std::span<const DecodedInstruction> instructions, uint64_t guest_base,
    size_t code_size, bool allow_external_transfers = false);

// Decode one complete instruction record. Rejects a byte span that contains
// zero or multiple instructions; useful for validating externally supplied
// translation-site metadata against its original instruction bytes.
DecodedInstruction DecodeGuestInstruction(std::span<const uint8_t> bytes,
                                           uint64_t guest_address);

} // namespace winand::guest
