#include "winand/guest_instruction_translation.h"

#include "winand/guest_segment_base_thunk.h"
#include "winand/guest_syscall_instruction.h"

#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <cstring>
#include <iomanip>
#include <stdexcept>
#include <sstream>

namespace winand::guest {
namespace {

uint8_t operation(GuestShadowOperation value) {
    return static_cast<uint8_t>(value);
}

std::string instruction_bytes(const DecodedInstruction& instruction) {
    std::ostringstream output;
    for (uint8_t index = 0; index < instruction.length; ++index) {
        if (index) output << ' ';
        output << std::hex << std::setw(2) << std::setfill('0')
               << static_cast<unsigned>(instruction.bytes[index]);
    }
    return output.str();
}

struct SegmentMemoryEncoding final {
    size_t modrm_offset = 0;
    uint8_t rex = 0x40;
    uint8_t opcode = 0;
    bool lock_prefix = false;
    bool has_rex = false;
    uint8_t modrm = 0;
};

bool decode_segment_memory_encoding(const DecodedInstruction& instruction,
                                    SegmentMemoryEncoding& encoding) noexcept {
    encoding = {};
    size_t offset = 0;
    while (offset < instruction.length) {
        const uint8_t value = instruction.bytes[offset];
        if (value == 0x26 || value == 0x2e || value == 0x36 ||
            value == 0x3e || value == 0x64 || value == 0x65 ||
            value == 0x66 || value == 0x67 || value == 0xf0 ||
            value == 0xf2 || value == 0xf3) {
            // A legacy prefix following a REX prefix makes that REX byte
            // ineffective; only a REX immediately preceding the opcode counts.
            encoding.rex = 0x40;
            encoding.has_rex = false;
            encoding.lock_prefix |= value == 0xf0;
            ++offset;
            continue;
        }
        if (value >= 0x40 && value <= 0x4f) {
            encoding.rex = value;
            encoding.has_rex = true;
            ++offset;
            continue;
        }
        break;
    }
    if (offset + 2 > instruction.length) return false;
    encoding.opcode = instruction.bytes[offset];
    encoding.modrm_offset = offset + 1;
    encoding.modrm = instruction.bytes[offset + 1];
    return (encoding.modrm >> 6) != 3;
}

void copy_segment_effective_address(const SegmentMemoryAccess& access,
                                    GuestShadowInstruction& result) {
    result.base_register = access.base_register;
    result.index_register = access.index_register;
    result.scale = access.index_register == 0xff ? 1 : access.scale;
    result.address_width_bits = access.address_width_bits;
    result.displacement = static_cast<int32_t>(access.displacement);
    result.compute_effective_address = true;
}

bool same_indirect_operand(const IndirectControlFlowOperand& left,
                           const IndirectControlFlowOperand& right) noexcept {
    return left.operand_index == right.operand_index &&
        left.is_memory == right.is_memory &&
        left.register_index == right.register_index &&
        left.base_register == right.base_register &&
        left.index_register == right.index_register &&
        left.scale == right.scale &&
        left.address_width_bits == right.address_width_bits &&
        left.segment_override == right.segment_override &&
        left.displacement == right.displacement &&
        left.displacement_offset == right.displacement_offset &&
        left.displacement_size == right.displacement_size &&
        left.instruction_pointer_relative == right.instruction_pointer_relative;
}

void emit32(std::vector<uint8_t>& code, uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        code.push_back(static_cast<uint8_t>(value >> shift));
}

void emit_lea_sum(std::vector<uint8_t>& code, unsigned destination,
                  unsigned index, unsigned scale) {
    if (destination >= 16 || index >= 16 ||
        (scale != 1 && scale != 2 && scale != 4 && scale != 8))
        throw std::runtime_error("invalid guest effective-address registers");
    const uint8_t rex = static_cast<uint8_t>(0x48 | ((destination >> 3) << 2) |
        ((index >> 3) << 1) | (destination >> 3));
    code.insert(code.end(), {rex, 0x8d,
        static_cast<uint8_t>(((destination & 7) << 3) | 4),
        static_cast<uint8_t>((std::countr_zero(scale) << 6) |
            ((index & 7) << 3) | (destination & 7))});
}

void emit_lea_rsp_sum(std::vector<uint8_t>& code, unsigned destination) {
    if (destination >= 16 || (destination & 7) == 4)
        throw std::runtime_error("invalid guest RSP effective-address register");
    const uint8_t rex = static_cast<uint8_t>(0x48 |
        ((destination >> 3) << 2) | ((destination >> 3) << 1));
    code.insert(code.end(), {rex, 0x8d,
        static_cast<uint8_t>(((destination & 7) << 3) | 4),
        static_cast<uint8_t>(((destination & 7) << 3) | 4)});
}

void emit_lea_displacement(std::vector<uint8_t>& code, unsigned destination,
                           int32_t displacement) {
    if (!displacement) return;
    const uint8_t rex = static_cast<uint8_t>(0x48 | ((destination >> 3) << 2) |
        (destination >> 3));
    code.insert(code.end(), {rex, 0x8d,
        static_cast<uint8_t>(0x80 | ((destination & 7) << 3) | (destination & 7))});
    emit32(code, static_cast<uint32_t>(displacement));
}

void emit_lea32_effective_address(std::vector<uint8_t>& code, unsigned destination,
        uint8_t base_register, uint8_t index_register, uint8_t scale,
        uint32_t displacement) {
    if (destination >= 16 || (base_register != 0xff && base_register >= 16) ||
        (index_register != 0xff && (index_register >= 16 || index_register == 4)) ||
        (scale != 1 && scale != 2 && scale != 4 && scale != 8))
        throw std::runtime_error("invalid 32-bit guest effective-address operands");

    if (base_register == 0xff && index_register == 0xff) {
        const uint8_t rex = static_cast<uint8_t>(0x40 | (destination >> 3));
        code.insert(code.end(), {rex,
            static_cast<uint8_t>(0xb8 | (destination & 7))});
        emit32(code, displacement);
        return;
    }

    uint8_t effective_base = base_register;
    if (effective_base == 4) {
        // The thunk has moved RSP down by 144 bytes. Restore the guest RSP
        // contribution modulo 2^32 in the displacement.
        displacement += 144;
    }
    const bool has_index = index_register != 0xff;
    const bool has_base = effective_base != 0xff;
    const bool sib = has_index || !has_base || (effective_base & 7) == 4;
    const uint8_t rex = static_cast<uint8_t>(0x40 | ((destination >> 3) << 2) |
        ((has_index ? index_register >> 3 : 0) << 1) |
        (has_base ? effective_base >> 3 : 0));
    code.push_back(rex);
    code.push_back(0x8d); // lea r32, [base + index*scale + disp32]
    code.push_back(static_cast<uint8_t>((has_base ? 0x80 : 0) |
        ((destination & 7) << 3) |
        (sib ? 4 : (effective_base & 7))));
    if (sib) {
        const uint8_t index = has_index ? index_register & 7 : 4;
        const uint8_t base = has_base ? effective_base & 7 : 5;
        code.push_back(static_cast<uint8_t>((std::countr_zero(scale) << 6) |
            (index << 3) | base));
    }
    emit32(code, displacement);
}

bool within_rel32(uintptr_t from_after_instruction, uintptr_t to,
                  int32_t& displacement) noexcept {
    if (to >= from_after_instruction) {
        const auto distance = to - from_after_instruction;
        if (distance > static_cast<uintptr_t>(INT32_MAX)) return false;
        displacement = static_cast<int32_t>(distance);
    } else {
        const auto distance = from_after_instruction - to;
        if (distance > static_cast<uintptr_t>(INT32_MAX) + 1) return false;
        displacement = static_cast<int32_t>(-static_cast<int64_t>(distance));
    }
    return true;
}

} // namespace

bool TranslateGuestSegmentInstruction(const DecodedInstruction& instruction,
                                      GuestShadowInstruction& result,
                                      std::string& error) {
    result = {};
    error.clear();
    result.guest_address = instruction.guest_address;
    result.instruction_length = instruction.length;
    result.replacement_length = instruction.length;

    if (instruction.is_indirect_branch) {
        error = "indirect guest control flow requires generation-aware dispatch";
        return false;
    }

    if (instruction.is_segment_base_instruction) {
        if (instruction.segment_base_operation == GuestSegmentBaseOperation::swap_gs) {
            error = "guest SWAPGS has no user-mode WUGE semantics";
            return false;
        }
        if (instruction.length < 5) {
            error = "guest segment-base instruction is too short for a shadow branch";
            return false;
        }
        if (instruction.segment_base_register == 4) {
            error = "guest segment-base instruction using RSP is unsupported";
            return false;
        }
        if (instruction.segment_base_width != 32 &&
            instruction.segment_base_width != 64) {
            error = "invalid guest segment-base operand width";
            return false;
        }
        result.register_index = instruction.segment_base_register;
        result.operand_width = instruction.segment_base_width;
        switch (instruction.segment_base_operation) {
            case GuestSegmentBaseOperation::read_fs:
                result.operation = operation(GuestShadowOperation::read_guest_fs_base);
                result.uses_guest_fs_base = true;
                return true;
            case GuestSegmentBaseOperation::write_fs:
                result.operation = operation(GuestShadowOperation::write_guest_fs_base);
                result.uses_guest_fs_base = true;
                return true;
            case GuestSegmentBaseOperation::read_gs:
                result.operation = operation(GuestShadowOperation::read_guest_gs_base);
                return true;
            case GuestSegmentBaseOperation::write_gs:
                result.operation = operation(GuestShadowOperation::write_guest_gs_base);
                return true;
            default:
                error = "unsupported dynamic guest segment-base instruction";
                return false;
        }
    }

    if (instruction.segment_accesses.empty()) {
        error = "instruction has no guest FS/GS access";
        return false;
    }
    if (instruction.segment_accesses.size() != 1) {
        error = "unsupported guest instruction with multiple FS/GS accesses";
        return false;
    }

    const auto& access = instruction.segment_accesses.front();
    const auto& bytes = instruction.bytes;
    const auto length = instruction.length;
    const uint8_t segment_prefix = access.segment == SegmentRegister::fs ? 0x64 : 0x65;
    result.uses_guest_fs_base = access.segment == SegmentRegister::fs;
    result.access_width = static_cast<uint8_t>(access.size_bits);
    result.address_width_bits = static_cast<uint8_t>(access.address_width_bits);
    if (access.segment == SegmentRegister::fs || access.segment == SegmentRegister::gs) {
        if (access.segment == SegmentRegister::gs && length == 5 &&
            bytes[0] == 0x65 && bytes[1] == 0x67 && bytes[2] == 0x4c &&
            bytes[3] == 0x8b && bytes[4] == 0x30 &&
            access.address_width_bits == 32 && access.base_register == 0 &&
            access.index_register == 0xff && access.data_register == 14 &&
            access.size_bits == 64 && access.reads && !access.writes &&
            access.segment_prefix_offset == 0) {
            result.operation = operation(GuestShadowOperation::gs_addr32_load_qword);
            result.register_index = 14;
            result.base_register = 0;
            return true;
        }
        if (access.instruction_pointer_relative ||
            (access.address_width_bits != 32 && access.address_width_bits != 64) ||
            (access.displacement_size != 0 && access.displacement_size != 1 &&
             access.displacement_size != sizeof(int32_t)) ||
            access.displacement < INT32_MIN || access.displacement > INT32_MAX) {
            error = "unsupported dynamic guest FS/GS address form: " +
                instruction_bytes(instruction);
            return false;
        }
        const bool valid_index = access.index_register == 0xff ||
            (access.index_register != 4 &&
             (access.scale == 1 || access.scale == 2 ||
              access.scale == 4 || access.scale == 8));
        // A thunk branch is five bytes. Expand short FS/GS operations in the
        // shadow image and retain their original source span in the PC map.
        result.replacement_length = (std::max)(length, uint8_t{5});
        if (access.locked_compare_exchange && access.reads && access.writes &&
            (access.size_bits == 8 || access.size_bits == 16 ||
             access.size_bits == 32 || access.size_bits == 64) &&
            access.data_register_size_bits == access.size_bits &&
            !access.data_register_is_high_byte && valid_index) {
            result.operation = operation(GuestShadowOperation::lock_cmpxchg_memory);
            result.register_index = access.data_register;
            result.access_width = static_cast<uint8_t>(access.size_bits);
            result.base_register = access.base_register;
            result.index_register = access.index_register;
            result.scale = access.index_register == 0xff ? 1 : access.scale;
            result.displacement = static_cast<int32_t>(access.displacement);
            result.compute_effective_address = true;
            return true;
        }
        if ((access.zero_extend_load || access.sign_extend_load) &&
            access.reads && !access.writes &&
            (access.data_register_size_bits == 32 ||
             access.data_register_size_bits == 64) && valid_index &&
            ((access.zero_extend_load &&
                (access.size_bits == 8 || access.size_bits == 16)) ||
             (access.sign_extend_load &&
                (access.size_bits == 8 || access.size_bits == 16 ||
                 (access.size_bits == 32 && access.data_register_size_bits == 64))))) {
            if (access.data_register == 4) {
                error = "dynamic guest FS/GS extending load cannot target RSP";
                return false;
            }
            if (access.zero_extend_load) {
                result.operation = operation(access.size_bits == 8
                    ? GuestShadowOperation::load_zero_extend_byte
                    : GuestShadowOperation::load_zero_extend_word);
            } else {
                result.operation = operation(access.size_bits == 8
                    ? GuestShadowOperation::load_sign_extend_byte
                    : access.size_bits == 16
                        ? GuestShadowOperation::load_sign_extend_word
                        : GuestShadowOperation::load_sign_extend_dword);
            }
            result.register_index = access.data_register;
            result.operand_width = static_cast<uint8_t>(
                access.data_register_size_bits);
            result.base_register = access.base_register;
            result.index_register = access.index_register;
            result.scale = access.index_register == 0xff ? 1 : access.scale;
            result.displacement = static_cast<int32_t>(access.displacement);
            result.compute_effective_address = true;
            return true;
        }
        if (access.plain_move && access.reads && !access.writes &&
            access.size_bits == 8 && access.data_register_size_bits == 8 &&
            !access.data_register_is_high_byte && valid_index) {
            if (access.data_register == 4) {
                error = "dynamic guest FS/GS byte load cannot target RSP";
                return false;
            }
            result.operation = operation(GuestShadowOperation::load_byte);
            result.register_index = access.data_register;
            result.base_register = access.base_register;
            result.index_register = access.index_register;
            result.scale = access.index_register == 0xff ? 1 : access.scale;
            result.displacement = static_cast<int32_t>(access.displacement);
            result.compute_effective_address = true;
            return true;
        }
        if (access.plain_move && access.reads && !access.writes &&
            access.size_bits == 16 && access.data_register_size_bits == 16 &&
            valid_index) {
            if (access.data_register == 4) {
                error = "dynamic guest FS/GS word load cannot target RSP";
                return false;
            }
            result.operation = operation(GuestShadowOperation::load_word);
            result.register_index = access.data_register;
            result.base_register = access.base_register;
            result.index_register = access.index_register;
            result.scale = access.index_register == 0xff ? 1 : access.scale;
            result.displacement = static_cast<int32_t>(access.displacement);
            result.compute_effective_address = true;
            return true;
        }
        if (access.plain_move && access.writes && !access.reads &&
            access.size_bits == 8 && access.data_register_size_bits == 8 &&
            !access.data_register_is_high_byte && valid_index) {
            result.operation = operation(GuestShadowOperation::store_byte);
            result.register_index = access.data_register;
            result.base_register = access.base_register;
            result.index_register = access.index_register;
            result.scale = access.index_register == 0xff ? 1 : access.scale;
            result.displacement = static_cast<int32_t>(access.displacement);
            result.compute_effective_address = true;
            return true;
        }
        if (access.plain_move && access.writes && !access.reads &&
            access.size_bits == 16 && access.data_register_size_bits == 16 &&
            valid_index) {
            result.operation = operation(GuestShadowOperation::store_word);
            result.register_index = access.data_register;
            result.base_register = access.base_register;
            result.index_register = access.index_register;
            result.scale = access.index_register == 0xff ? 1 : access.scale;
            result.displacement = static_cast<int32_t>(access.displacement);
            result.compute_effective_address = true;
            return true;
        }
        if (access.plain_move &&
            access.data_register_size_bits == access.size_bits &&
            (access.size_bits == 32 || access.size_bits == 64) &&
            access.reads != access.writes &&
            valid_index) {
            if (access.reads && access.data_register == 4) {
                error = "dynamic guest FS/GS load cannot target RSP";
                return false;
            }
            result.operation = operation(access.reads
                ? (access.size_bits == 64 ? GuestShadowOperation::load_qword
                                          : GuestShadowOperation::load_dword)
                : (access.size_bits == 64 ? GuestShadowOperation::store_qword
                                          : GuestShadowOperation::store_dword));
            result.register_index = access.data_register;
            result.base_register = access.base_register;
            result.index_register = access.index_register;
            result.scale = access.index_register == 0xff ? 1 : access.scale;
            result.displacement = static_cast<int32_t>(access.displacement);
            result.compute_effective_address = true;
            return true;
        }
        // Decode common immediate and register operations from their semantic
        // ModRM form rather than requiring an absolute SIB address. The guest
        // effective address is calculated by the shared thunk, so base/index,
        // displacement, and address-size override forms share one path.
        SegmentMemoryEncoding memory_encoding{};
        if (decode_segment_memory_encoding(instruction, memory_encoding) &&
            !memory_encoding.lock_prefix &&
            (access.operand_index == 0 ||
             (access.operand_index == 1 &&
              (memory_encoding.opcode == 0x3a || memory_encoding.opcode == 0x3b))) &&
            !access.instruction_pointer_relative &&
            (access.address_width_bits == 32 || access.address_width_bits == 64) &&
            valid_index) {
            const auto opcode = memory_encoding.opcode;
            const auto modrm = memory_encoding.modrm;
            const auto group = static_cast<uint8_t>((modrm >> 3) & 7);
            const auto rex = memory_encoding.rex;
            const auto immediate_offset = instruction.length >= 4
                ? static_cast<size_t>(instruction.length - 4) : instruction.length;
            const bool has_trailing_imm32 = immediate_offset >=
                memory_encoding.modrm_offset + 1;
            const bool byte_width = access.size_bits == 8;
            const bool word_width = access.size_bits == 16;
            const bool supported_width = byte_width || word_width ||
                access.size_bits == 32 || access.size_bits == 64;
            const auto copy_immediate = [&](size_t width) {
                result.immediate = 0;
                if (width <= instruction.length)
                    std::memcpy(&result.immediate,
                        bytes.data() + instruction.length - width, width);
            };

            if (((opcode == 0xf6 && group == 0 && byte_width) ||
                 (opcode == 0xf7 && group == 0 && !byte_width)) &&
                access.reads && !access.writes && supported_width) {
                const size_t immediate_width = byte_width ? 1 : word_width ? 2 : 4;
                if (instruction.length < immediate_width ||
                    instruction.length - immediate_width < memory_encoding.modrm_offset + 1) {
                    error = "truncated guest FS/GS TEST immediate";
                    return false;
                }
                result.operation = operation(byte_width
                    ? GuestShadowOperation::test_imm8
                    : GuestShadowOperation::test_imm32);
                result.access_width = static_cast<uint8_t>(access.size_bits);
                copy_immediate(immediate_width);
                copy_segment_effective_address(access, result);
                return true;
            }
            if (opcode == 0xc7 && group == 0 && !access.reads && access.writes &&
                (access.size_bits == 32 || access.size_bits == 64) && has_trailing_imm32) {
                result.operation = operation(access.size_bits == 64
                    ? GuestShadowOperation::store_imm64
                    : GuestShadowOperation::store_imm32);
                std::memcpy(&result.immediate, bytes.data() + immediate_offset,
                            sizeof(result.immediate));
                copy_segment_effective_address(access, result);
                return true;
            }
            if ((opcode == 0x80 || opcode == 0x81 || opcode == 0x83) &&
                group == 7 && access.reads && !access.writes && supported_width) {
                const bool imm8 = opcode == 0x80 || opcode == 0x83;
                if ((opcode == 0x80) != byte_width ||
                    (opcode != 0x80 && byte_width)) {
                    error = "guest FS/GS CMP immediate width does not match its opcode";
                    return false;
                }
                const size_t immediate_width = imm8 ? 1 : word_width ? 2 : 4;
                if (instruction.length < immediate_width ||
                    instruction.length - immediate_width < memory_encoding.modrm_offset + 1) {
                    error = "truncated guest FS/GS CMP immediate";
                    return false;
                }
                result.operation = operation(imm8
                    ? GuestShadowOperation::compare_imm8
                    : GuestShadowOperation::compare_imm32);
                result.access_width = static_cast<uint8_t>(access.size_bits);
                copy_immediate(immediate_width);
                copy_segment_effective_address(access, result);
                return true;
            }
            if ((opcode == 0x38 || opcode == 0x39 ||
                 opcode == 0x3a || opcode == 0x3b || opcode == 0x84 || opcode == 0x85) &&
                access.reads && !access.writes && supported_width) {
                const bool byte_operation = opcode == 0x38 || opcode == 0x3a || opcode == 0x84;
                if (byte_operation != byte_width) {
                    error = "guest FS/GS byte compare/test width does not match its opcode";
                    return false;
                }
                const auto source = static_cast<uint8_t>(
                    ((modrm >> 3) & 7) | ((rex & 4) ? 8 : 0));
                if (source == 4 || (byte_width && !memory_encoding.has_rex &&
                    source >= 4 && source <= 7)) {
                    error = "dynamic guest FS/GS register operation uses unsupported RSP or high-byte register";
                    return false;
                }
                result.operation = operation(opcode == 0x38 || opcode == 0x39
                    ? GuestShadowOperation::compare_register
                    : opcode == 0x3a || opcode == 0x3b
                        ? GuestShadowOperation::compare_register_memory
                        : GuestShadowOperation::test_register);
                result.register_index = source;
                result.access_width = static_cast<uint8_t>(access.size_bits);
                copy_segment_effective_address(access, result);
                return true;
            }
        }

        // Read-modify-write integer operations use the same immutable shadow
        // thunk as MOV/CMP/TEST. Keep LOCK-prefixed forms rejected here: the
        // non-atomic thunk must never silently weaken guest atomicity.
        SegmentMemoryEncoding arithmetic_encoding{};
        if (decode_segment_memory_encoding(instruction, arithmetic_encoding) &&
            !arithmetic_encoding.lock_prefix && access.operand_index == 0 &&
            access.reads && access.writes &&
            !access.instruction_pointer_relative &&
            (access.address_width_bits == 32 || access.address_width_bits == 64) &&
            (access.size_bits == 8 || access.size_bits == 16 ||
             access.size_bits == 32 || access.size_bits == 64) && valid_index) {
            const auto opcode = arithmetic_encoding.opcode;
            const auto group = static_cast<uint8_t>(
                (arithmetic_encoding.modrm >> 3) & 7);
            const auto rex = arithmetic_encoding.rex;

            if ((opcode == 0x80 || opcode == 0x81 || opcode == 0x83) &&
                (group == 0 || group == 1 || group == 4 ||
                 group == 5 || group == 6)) {
                const bool imm8 = opcode == 0x80 || opcode == 0x83;
                if ((opcode == 0x80) != (access.size_bits == 8) ||
                    (opcode != 0x80 && access.size_bits == 8)) {
                    error = "guest FS/GS arithmetic immediate width does not match its opcode";
                    return false;
                }
                const size_t immediate_width = imm8 ? 1 :
                    access.size_bits == 16 ? 2 : 4;
                if (instruction.length < immediate_width ||
                    instruction.length - immediate_width <
                        arithmetic_encoding.modrm_offset + 1) {
                    error = "truncated guest FS/GS arithmetic immediate";
                    return false;
                }
                const auto operation_kind = group == 0
                    ? (imm8 ? GuestShadowOperation::add_imm8 : GuestShadowOperation::add_imm32)
                    : group == 1
                        ? (imm8 ? GuestShadowOperation::or_imm8 : GuestShadowOperation::or_imm32)
                        : group == 4
                            ? (imm8 ? GuestShadowOperation::and_imm8 : GuestShadowOperation::and_imm32)
                            : group == 5
                                ? (imm8 ? GuestShadowOperation::sub_imm8 : GuestShadowOperation::sub_imm32)
                                : (imm8 ? GuestShadowOperation::xor_imm8 : GuestShadowOperation::xor_imm32);
                result.operation = operation(operation_kind);
                result.access_width = static_cast<uint8_t>(access.size_bits);
                result.immediate = 0;
                std::memcpy(&result.immediate,
                    bytes.data() + instruction.length - immediate_width,
                    immediate_width);
                copy_segment_effective_address(access, result);
                return true;
            }

            if (opcode == 0x00 || opcode == 0x01 || opcode == 0x08 ||
                opcode == 0x09 || opcode == 0x20 || opcode == 0x21 ||
                opcode == 0x28 || opcode == 0x29 || opcode == 0x30 ||
                opcode == 0x31) {
                const bool byte_operation = (opcode & 1) == 0;
                if (byte_operation != (access.size_bits == 8)) {
                    error = "guest FS/GS arithmetic byte width does not match its opcode";
                    return false;
                }
                const auto source = static_cast<uint8_t>(
                    ((arithmetic_encoding.modrm >> 3) & 7) | ((rex & 4) ? 8 : 0));
                if (access.size_bits == 8 && !arithmetic_encoding.has_rex &&
                    source >= 4 && source <= 7) {
                    error = "dynamic guest FS/GS arithmetic uses unsupported high-byte register";
                    return false;
                }
                result.operation = operation(opcode == 0x00 || opcode == 0x01
                    ? GuestShadowOperation::add_register
                    : opcode == 0x08 || opcode == 0x09
                        ? GuestShadowOperation::or_register
                        : opcode == 0x20 || opcode == 0x21
                            ? GuestShadowOperation::and_register
                            : opcode == 0x28 || opcode == 0x29
                                ? GuestShadowOperation::sub_register
                                : GuestShadowOperation::xor_register);
                result.register_index = source;
                result.access_width = static_cast<uint8_t>(access.size_bits);
                copy_segment_effective_address(access, result);
                return true;
            }

            // Unary arithmetic and shifts are also memory read-modify-write
            // operations. Keep their original group selector in register_index
            // so the emitter can reproduce the exact architectural operation.
            const bool scalar_width = access.size_bits == 8 ||
                access.size_bits == 16 || access.size_bits == 32 ||
                access.size_bits == 64;
            if (scalar_width) {
                GuestShadowOperation unary = GuestShadowOperation::none;
                if ((opcode == 0xfe || opcode == 0xff) && group <= 1 &&
                    (opcode == 0xfe ? access.size_bits == 8 : access.size_bits != 8)) {
                    unary = group == 0 ? GuestShadowOperation::increment_memory
                                       : GuestShadowOperation::decrement_memory;
                } else if ((opcode == 0xf6 || opcode == 0xf7) &&
                           (group == 2 || group == 3) &&
                           (opcode == 0xf6 ? access.size_bits == 8 : access.size_bits != 8)) {
                    unary = group == 2 ? GuestShadowOperation::bitwise_not_memory
                                       : GuestShadowOperation::negate_memory;
                }
                if (unary != GuestShadowOperation::none) {
                    result.operation = operation(unary);
                    result.access_width = static_cast<uint8_t>(access.size_bits);
                    copy_segment_effective_address(access, result);
                    return true;
                }

                const bool shift_opcode = opcode == 0xc0 || opcode == 0xc1 ||
                    opcode == 0xd0 || opcode == 0xd1 ||
                    opcode == 0xd2 || opcode == 0xd3;
                if (shift_opcode && group <= 7 &&
                    ((opcode & 1) == 0) == (access.size_bits == 8)) {
                    const bool immediate_count = opcode == 0xc0 || opcode == 0xc1;
                    const bool implicit_one = opcode == 0xd0 || opcode == 0xd1;
                    result.operation = operation(immediate_count
                        ? GuestShadowOperation::shift_immediate
                        : implicit_one ? GuestShadowOperation::shift_one
                                       : GuestShadowOperation::shift_cl);
                    result.register_index = group;
                    result.access_width = static_cast<uint8_t>(access.size_bits);
                    if (immediate_count) {
                        if (instruction.length < 1 ||
                            arithmetic_encoding.modrm_offset + 1 >= instruction.length) {
                            error = "truncated guest FS/GS shift immediate";
                            return false;
                        }
                        result.immediate = bytes[instruction.length - 1];
                    } else if (implicit_one) {
                        result.immediate = 1;
                    }
                    copy_segment_effective_address(access, result);
                    return true;
                }
            }
        }

        if ((length == 12 || length == 13) && bytes[0] == segment_prefix &&
            ((length == 12 && bytes[1] == 0xf7 && bytes[2] == 0x04 && bytes[3] == 0x25) ||
             (length == 13 && (bytes[1] == 0x48 || bytes[1] == 0x4c) &&
              bytes[2] == 0xf7 && bytes[3] == 0x04 && bytes[4] == 0x25)) && access.reads &&
            !access.writes &&
            ((length == 12 && access.size_bits == 32) ||
             (length == 13 && access.size_bits == 64))) {
            if (!access.absolute_address || access.displacement_size != sizeof(int32_t)) {
                error = "unsupported dynamic guest FS/GS TEST address form";
                return false;
            }
            result.displacement = static_cast<int32_t>(access.displacement);
            result.operation = operation(GuestShadowOperation::test_imm32);
            result.access_width = static_cast<uint8_t>(access.size_bits);
            std::memcpy(&result.immediate, bytes.data() + length - 4,
                        sizeof(result.immediate));
            return true;
        }
        if ((length == 12 || length == 13) && bytes[0] == segment_prefix &&
            ((length == 12 && bytes[1] == 0xc7 && bytes[2] == 0x04 && bytes[3] == 0x25) ||
             (length == 13 && (bytes[1] == 0x48 || bytes[1] == 0x4c) &&
              bytes[2] == 0xc7 && bytes[3] == 0x04 && bytes[4] == 0x25)) && !access.reads &&
            access.writes && access.size_bits == 32) {
            if (!access.absolute_address || access.displacement_size != sizeof(int32_t)) {
                error = "unsupported dynamic guest FS/GS store address form";
                return false;
            }
            result.displacement = static_cast<int32_t>(access.displacement);
            result.operation = operation(GuestShadowOperation::store_imm32);
            result.access_width = static_cast<uint8_t>(access.size_bits);
            std::memcpy(&result.immediate, bytes.data() + length - 4,
                        sizeof(result.immediate));
            return true;
        }
        if (length == 13 && bytes[0] == segment_prefix &&
            (bytes[1] == 0x48 || bytes[1] == 0x4c) && bytes[2] == 0xc7 &&
            bytes[3] == 0x04 && bytes[4] == 0x25 && !access.reads &&
            access.writes && access.size_bits == 64) {
            if (!access.absolute_address || access.displacement_size != sizeof(int32_t)) {
                error = "unsupported dynamic guest FS/GS store address form";
                return false;
            }
            result.displacement = static_cast<int32_t>(access.displacement);
            result.operation = operation(GuestShadowOperation::store_imm64);
            std::memcpy(&result.immediate, bytes.data() + 9, sizeof(result.immediate));
            return true;
        }
        if ((length == 9 || length == 10) && bytes[0] == segment_prefix &&
            ((length == 9 && bytes[1] == 0x83 && bytes[2] == 0x3c && bytes[3] == 0x25) ||
             (length == 10 && bytes[1] == 0x48 && bytes[2] == 0x83 &&
              bytes[3] == 0x3c && bytes[4] == 0x25)) && access.reads &&
            !access.writes && (access.size_bits == 32 || access.size_bits == 64)) {
            if (!access.absolute_address || access.displacement_size != sizeof(int32_t)) {
                error = "unsupported dynamic guest FS/GS compare address form";
                return false;
            }
            result.displacement = static_cast<int32_t>(access.displacement);
            result.operation = operation(GuestShadowOperation::compare_imm8);
            result.access_width = static_cast<uint8_t>(access.size_bits);
            result.immediate = bytes[length - 1];
            return true;
        }
        size_t push_opcode = 0;
        while (push_opcode < length) {
            const uint8_t prefix = bytes[push_opcode];
            if (prefix == 0x64 || prefix == 0x65 || prefix == 0x67 ||
                (prefix >= 0x40 && prefix <= 0x4f)) {
                ++push_opcode;
                continue;
            }
            break;
        }
        if (push_opcode + 2 <= length && bytes[push_opcode] == 0xff &&
            ((bytes[push_opcode + 1] >> 3) & 7) == 6 &&
            (bytes[push_opcode + 1] >> 6) != 3 && access.reads &&
            !access.writes && access.size_bits == 64 &&
            !access.instruction_pointer_relative) {
            result.operation = operation(GuestShadowOperation::push_qword);
            result.displacement = static_cast<int32_t>(access.displacement);
            result.base_register = access.base_register;
            result.index_register = access.index_register;
            result.scale = access.index_register == 0xff ? 1 : access.scale;
            result.compute_effective_address = true;
            return true;
        }
        if ((length == 8 || length == 9) && bytes[0] == segment_prefix &&
            access.reads && !access.writes && access.absolute_address &&
            access.displacement_size == sizeof(int32_t)) {
            const bool has_rex = length == 9;
            const size_t opcode_index = has_rex ? 2 : 1;
            const size_t modrm_index = opcode_index + 1;
            const size_t sib_index = modrm_index + 1;
            const size_t displacement_index = sib_index + 1;
            const uint8_t rex = has_rex ? bytes[1] : 0x40;
            const bool supported_rex = !has_rex ||
                (rex >= 0x40 && rex <= 0x4f && (rex & 0x03) == 0 &&
                 (((rex & 0x08) != 0) == (access.size_bits == 64)));
            if (bytes[opcode_index] == 0x39 && bytes[sib_index] == 0x25 &&
                (bytes[modrm_index] & 0xc7) == 0x04 &&
                displacement_index + sizeof(int32_t) == length &&
                (access.size_bits == 32 || access.size_bits == 64) &&
                supported_rex) {
                const auto reg = static_cast<uint8_t>(
                    ((bytes[modrm_index] >> 3) & 7) | ((rex & 4) << 1));
                if (reg != 4) {
                    result.operation = operation(GuestShadowOperation::compare_register);
                    result.register_index = reg;
                    result.access_width = static_cast<uint8_t>(access.size_bits);
                    result.displacement = static_cast<int32_t>(access.displacement);
                    return true;
                }
            }
        }
        if (length == 9 && bytes[0] == segment_prefix && bytes[1] == 0x0f &&
            bytes[2] == 0xb7 && access.reads && !access.writes &&
            access.absolute_address && access.displacement_size == sizeof(int32_t) &&
            access.size_bits == 16 && (bytes[3] & 0xc7) == 0x04 && bytes[4] == 0x25) {
            result.operation = operation(GuestShadowOperation::load_zero_extend_word);
            result.register_index = static_cast<uint8_t>((bytes[3] >> 3) & 7);
            if (result.register_index == 4) {
                error = "guest GS MOVZX cannot target RSP";
                return false;
            }
            result.displacement = static_cast<int32_t>(access.displacement);
            return true;
        }
        if (length == 9 && bytes[0] == segment_prefix && bytes[1] == 0x66 &&
            bytes[2] == 0x89 && !access.reads && access.writes &&
            access.absolute_address && access.displacement_size == sizeof(int32_t) &&
            access.size_bits == 16 && (bytes[3] & 0xc7) == 0x04 && bytes[4] == 0x25) {
            result.operation = operation(GuestShadowOperation::store_word);
            result.register_index = static_cast<uint8_t>((bytes[3] >> 3) & 7);
            if (result.register_index == 4) {
                error = "guest GS word store cannot source RSP";
                return false;
            }
            result.displacement = static_cast<int32_t>(access.displacement);
            return true;
        }
        if ((length == 10 || length == 11) && bytes[0] == segment_prefix && bytes[1] == 0xf0) {
            const bool has_rex = length == 11;
            const uint8_t rex = has_rex ? bytes[2] : 0x40;
            const size_t opcode_index = has_rex ? 3 : 2;
            const size_t modrm_index = opcode_index + 2;
            const size_t sib_index = modrm_index + 1;
            if ((has_rex && (rex < 0x40 || rex > 0x4f || (rex & 0x0b) != 0)) ||
                bytes[opcode_index] != 0x0f || bytes[opcode_index + 1] != 0xb1 ||
                (bytes[modrm_index] & 0xc7) != 0x04 || bytes[sib_index] != 0x25 ||
                !access.reads || access.size_bits != 32 || !access.absolute_address ||
                access.displacement_size != sizeof(int32_t)) {
                error = "unsupported dynamic guest FS/GS atomic form";
                return false;
            }
            result.displacement = static_cast<int32_t>(access.displacement);
            result.operation = operation(GuestShadowOperation::lock_cmpxchg_dword);
            result.register_index = static_cast<uint8_t>(
                ((bytes[modrm_index] >> 3) & 7) | ((rex & 4) << 1));
            return true;
        }
        if ((length == 8 || length == 9) && bytes[0] == segment_prefix &&
            access.reads != access.writes &&
            (access.size_bits == 32 || access.size_bits == 64)) {
            const bool has_rex = length == 9;
            const size_t opcode_index = has_rex ? 2 : 1;
            const size_t modrm_index = opcode_index + 1;
            const size_t sib_index = modrm_index + 1;
            const size_t disp_index = sib_index + 1;
            const uint8_t rex = has_rex ? bytes[1] : 0x40;
            const uint8_t opcode = bytes[opcode_index];
            if ((has_rex && (rex < 0x40 || rex > 0x4f || (rex & 0x03) != 0)) ||
                ((rex & 0x08) != 0) != (access.size_bits == 64) ||
                (opcode != 0x8b && opcode != 0x89) ||
                (bytes[modrm_index] & 0xc7) != 0x04 ||
                bytes[sib_index] != 0x25 || disp_index + sizeof(int32_t) != length ||
                (opcode == 0x8b) != access.reads || !access.absolute_address ||
                access.displacement_size != sizeof(int32_t)) {
                error = "unsupported dynamic guest FS/GS MOV form";
                return false;
            }
            const unsigned reg = ((bytes[modrm_index] >> 3) & 7) | ((rex & 4) << 1);
            if (reg == 4) {
                error = opcode == 0x8b ? "dynamic FS/GS load cannot target RSP"
                                       : "dynamic FS/GS store cannot source RSP";
                return false;
            }
            result.displacement = static_cast<int32_t>(access.displacement);
            result.register_index = static_cast<uint8_t>(reg);
            result.operation = operation(opcode == 0x8b
                ? (access.size_bits == 64 ? GuestShadowOperation::load_qword
                                          : GuestShadowOperation::load_dword)
                : (access.size_bits == 64 ? GuestShadowOperation::store_qword
                                          : GuestShadowOperation::store_dword));
            return true;
        }
        std::ostringstream detail;
        detail << "unsupported dynamic guest FS/GS instruction form at "
               << instruction_bytes(instruction) << " (width=" << access.size_bits
               << ", data_width=" << access.data_register_size_bits
               << ", reg=" << static_cast<unsigned>(access.data_register)
               << ", base=" << static_cast<unsigned>(access.base_register)
               << ", index=" << static_cast<unsigned>(access.index_register)
               << ", scale=" << static_cast<unsigned>(access.scale)
               << ", read=" << access.reads << ", write=" << access.writes
               << ", move=" << access.plain_move << ", addr_width="
               << static_cast<unsigned>(access.address_width_bits) << ')';
        error = detail.str();
        return false;
    }

    std::ostringstream detail;
    detail << "unsupported dynamic guest segment operation (segment="
           << (access.segment == SegmentRegister::fs ? "FS" : "GS")
           << ", read=" << access.reads << ", write=" << access.writes
           << ", absolute=" << access.absolute_address << ", disp=0x"
           << std::hex << access.displacement << ", disp_size=" << std::dec
           << static_cast<unsigned>(access.displacement_size) << ", size="
           << access.size_bits << ", bytes=" << instruction_bytes(instruction) << ')';
    error = detail.str();
    return false;
}

bool ClassifyGuestInstruction(const DecodedInstruction& instruction,
                              GuestInstructionSemantics& result,
                              std::string& error) {
    result = {};
    error.clear();
    if (!instruction.length || instruction.length > instruction.bytes.size()) {
        error = "decoded guest instruction has an invalid length";
        return false;
    }
    if (instruction.is_far_control_flow) {
        error = "far guest control-flow instructions have no WUGE adapter";
        return false;
    }
    if (instruction.is_software_interrupt) {
        if (instruction.length == 1 && instruction.bytes[0] == 0xcc) {
            result.kind = GuestInstructionKind::breakpoint;
            return true;
        }
        error = "guest software interrupt has no WUGE syscall or exception adapter";
        return false;
    }
    if (instruction.is_guest_system_transition) {
        error = "guest SYSENTER, SYSEXIT, and SYSRET have no WUGE system-transition adapter";
        return false;
    }
    if (instruction.is_host_segment_selector_access) {
        error = "guest FS/GS selector access has no guest-owned WUGE adapter";
        return false;
    }
    if (instruction.is_syscall) {
        if (instruction.length != 2 || !IsExactGuestSyscall(std::span<const uint8_t>(
                instruction.bytes.data(), instruction.length))) {
            error = "prefixed or malformed guest SYSCALL is unsupported";
            return false;
        }
        result.kind = GuestInstructionKind::syscall;
        return true;
    }
    // Guest calls and returns cross immutable shadow generations through the
    // dispatcher. Classify them before FS/GS memory operations so an indirect
    // call such as CALL GS:[disp32] is not mistaken for an ordinary TLS load.
    if (instruction.is_call) {
        result.kind = GuestInstructionKind::control_flow;
        result.control_flow = GuestControlFlowKind::call;
        return true;
    }
    if (instruction.is_return) {
        result.kind = GuestInstructionKind::control_flow;
        result.control_flow = GuestControlFlowKind::return_from_call;
        return true;
    }
    if (instruction.is_indirect_branch && instruction.is_unconditional_branch) {
        result.kind = GuestInstructionKind::control_flow;
        result.control_flow = GuestControlFlowKind::indirect_jump;
        return true;
    }
    if (instruction.is_conditional_branch) {
        if (!instruction.direct_control_flow_target) {
            error = "guest conditional branch has no decoded direct target";
            return false;
        }
        if (instruction.is_loop_branch) {
            if (instruction.address_width_bits != 32 &&
                instruction.address_width_bits != 64) {
                error = "guest LOOP/JRCXZ address width is unsupported";
                return false;
            }
            result.kind = GuestInstructionKind::control_flow;
            result.control_flow = GuestControlFlowKind::loop_branch;
            return true;
        }
        if (!instruction.has_condition_code) {
            error = "guest conditional branch has no supported condition semantics";
            return false;
        }
        result.kind = GuestInstructionKind::control_flow;
        result.control_flow = GuestControlFlowKind::conditional_branch;
        return true;
    }
    if (instruction.is_unconditional_branch && !instruction.is_call &&
        !instruction.is_indirect_branch) {
        if (!instruction.direct_control_flow_target) {
            error = "guest direct jump has no decoded target";
            return false;
        }
        result.kind = GuestInstructionKind::control_flow;
        result.control_flow = GuestControlFlowKind::direct_jump;
        return true;
    }
    if (instruction.has_ignored_fs_gs_override &&
        !instruction.is_segment_base_instruction &&
        instruction.segment_accesses.empty()) {
        // x86 ignores FS/GS override prefixes when no memory operand consumes
        // them. Preserve those bytes exactly; no host segment base is read.
        return true;
    }
    if (instruction.is_segment_base_instruction ||
        !instruction.segment_accesses.empty()) {
        if (!TranslateGuestSegmentInstruction(instruction, result.segment, error))
            return false;
        result.kind = GuestInstructionKind::segment;
    }
    return true;
}

bool ResolveGuestIndirectBranchTarget(
        const DecodedInstruction& instruction,
        const GuestRegisterContext& registers,
        uint64_t guest_fs_base, uint64_t guest_gs_base,
        GuestIndirectTargetReader read_target, void* reader_context,
        uint64_t& target, std::string& error) {
    target = 0;
    error.clear();
    if (!instruction.length ||
        instruction.length > DecodedInstruction::kMaximumLength) {
        error = "indirect branch instruction length is invalid";
        return false;
    }
    DecodedInstruction verified;
    try {
        verified = DecodeGuestInstruction(
            std::span<const uint8_t>(instruction.bytes.data(), instruction.length),
            instruction.guest_address);
    } catch (const std::exception&) {
        error = "indirect branch instruction bytes cannot be decoded";
        return false;
    }
    const bool operand_metadata_matches =
        instruction.indirect_control_flow_operand &&
        verified.indirect_control_flow_operand &&
        same_indirect_operand(*instruction.indirect_control_flow_operand,
                              *verified.indirect_control_flow_operand);
    if (verified.is_call != instruction.is_call ||
        verified.is_far_control_flow != instruction.is_far_control_flow ||
        verified.is_indirect_branch != instruction.is_indirect_branch ||
        !operand_metadata_matches || !verified.is_indirect_branch ||
        !verified.indirect_control_flow_operand ||
        verified.is_far_control_flow ||
        (!verified.is_call && !verified.is_unconditional_branch)) {
        error = "indirect branch bytes and decoded operand metadata disagree";
        return false;
    }

    const auto& operand = *verified.indirect_control_flow_operand;
    if (!operand.is_memory) {
        if (operand.register_index >= registers.general.size()) {
            error = "indirect branch register is outside the guest register file";
            return false;
        }
        target = registers.general[operand.register_index];
        return true;
    }

    if (!read_target ||
        (operand.address_width_bits != 32 && operand.address_width_bits != 64) ||
        (operand.base_register != 0xff && operand.base_register >= registers.general.size()) ||
        (operand.index_register != 0xff &&
            (operand.index_register >= registers.general.size() ||
             operand.index_register == 4)) ||
        (operand.scale != 1 && operand.scale != 2 &&
         operand.scale != 4 && operand.scale != 8)) {
        error = "indirect branch memory operand has unsupported address metadata";
        return false;
    }

    uint64_t effective_offset = static_cast<uint64_t>(operand.displacement);
    if (operand.instruction_pointer_relative) {
        effective_offset += instruction.guest_address + instruction.length;
    } else if (operand.base_register != 0xff) {
        effective_offset += registers.general[operand.base_register];
    }
    if (operand.index_register != 0xff) {
        effective_offset += registers.general[operand.index_register] * operand.scale;
    }
    if (operand.address_width_bits == 32)
        effective_offset = static_cast<uint32_t>(effective_offset);

    uint64_t guest_address = effective_offset;
    if (operand.segment_override == SegmentRegister::fs)
        guest_address += guest_fs_base;
    else if (operand.segment_override == SegmentRegister::gs)
        guest_address += guest_gs_base;

    if (!read_target(guest_address, target, reader_context)) {
        target = 0;
        error = "cannot read the indirect branch target from guest memory";
        return false;
    }
    return true;
}

bool EmitGuestInstruction(const DecodedInstruction& decoded,
                          const GuestInstructionSemantics& semantics,
                          uintptr_t site_address, uintptr_t thunk_address,
                          uintptr_t helper_address,
                          GuestSegmentTranslation& result,
                          std::string& error) {
    result = {};
    error.clear();

    GuestInstructionSemantics classified{};
    if (!ClassifyGuestInstruction(decoded, classified, error))
        return false;
    if (semantics != classified) {
        error = "guest instruction semantics do not match shared classification";
        return false;
    }

    switch (semantics.kind) {
        case GuestInstructionKind::ordinary:
            result.replacement.assign(decoded.bytes.begin(),
                decoded.bytes.begin() + decoded.length);
            return true;
        case GuestInstructionKind::syscall:
            if (!decoded.is_syscall || decoded.length != 2 || !IsExactGuestSyscall(
                    std::span<const uint8_t>(decoded.bytes.data(), decoded.length))) {
                error = "guest SYSCALL semantics do not match its decoded bytes";
                return false;
            }
            result.replacement.resize(decoded.length);
            if (!EmitGuestSyscallGatewayTrap(
                    std::span<const uint8_t>(decoded.bytes.data(), decoded.length),
                    std::span<uint8_t>(result.replacement))) {
                error = "cannot emit the shared guest syscall gateway trap";
                return false;
            }
            return true;
        case GuestInstructionKind::breakpoint:
            if (!decoded.is_software_interrupt || decoded.length != 1 ||
                decoded.bytes[0] != 0xcc) {
                error = "guest breakpoint semantics do not match an INT3 instruction";
                return false;
            }
            result.replacement = {0xcc};
            return true;
        case GuestInstructionKind::segment:
            return EmitGuestSegmentInstruction(semantics.segment, site_address,
                thunk_address, helper_address, result, error);
        case GuestInstructionKind::control_flow:
            return EmitGuestControlFlowInstruction(decoded, semantics.control_flow,
                result, error);
    }
    error = "invalid guest instruction semantic kind";
    return false;
}

bool EmitGuestControlFlowInstruction(const DecodedInstruction& decoded,
                                     GuestControlFlowKind kind,
                                     GuestSegmentTranslation& result,
                                     std::string& error) {
    result = {};
    error.clear();
    const bool matches = kind == GuestControlFlowKind::call
        ? decoded.is_call
        : kind == GuestControlFlowKind::indirect_jump
            ? decoded.is_indirect_branch && decoded.is_unconditional_branch &&
                !decoded.is_call
            : kind == GuestControlFlowKind::return_from_call
                ? decoded.is_return
                : kind == GuestControlFlowKind::direct_jump
                    ? decoded.is_unconditional_branch && !decoded.is_call &&
                        !decoded.is_indirect_branch && decoded.direct_control_flow_target.has_value()
                    : kind == GuestControlFlowKind::conditional_branch
                        ? decoded.is_conditional_branch && decoded.has_condition_code &&
                            decoded.direct_control_flow_target.has_value()
                        : kind == GuestControlFlowKind::loop_branch
                            ? decoded.is_loop_branch && decoded.is_conditional_branch &&
                                decoded.direct_control_flow_target.has_value() &&
                                (decoded.address_width_bits == 32 ||
                                 decoded.address_width_bits == 64)
                            : false;
    if (!matches || decoded.is_far_control_flow || decoded.length == 0 ||
        decoded.length > decoded.bytes.size()) {
        error = "guest control-flow kind does not match its decoded instruction";
        return false;
    }
    if (kind == GuestControlFlowKind::indirect_jump &&
        !decoded.indirect_control_flow_operand) {
        error = "guest indirect jump target is not a supported near operand";
        return false;
    }
    if (kind == GuestControlFlowKind::call &&
        !decoded.direct_control_flow_target &&
        !decoded.indirect_control_flow_operand) {
        error = "guest call target is not a supported near control-flow operand";
        return false;
    }
    if (kind == GuestControlFlowKind::return_from_call &&
        !((decoded.length == 1 && decoded.bytes[0] == 0xc3) ||
          (decoded.length == 3 && decoded.bytes[0] == 0xc2))) {
        error = "guest return instruction form is unsupported";
        return false;
    }
    const size_t replacement_length = (std::max)(size_t{2},
        static_cast<size_t>(decoded.length));
    result.replacement.assign(replacement_length, 0x90);
    result.replacement[0] = 0x0f;
    result.replacement[1] = 0x0b;
    return true;
}

bool EmitGuestSegmentInstruction(const GuestShadowInstruction& instruction,
                                 uintptr_t site_address, uintptr_t thunk_address,
                                 uintptr_t helper_address,
                                 GuestSegmentTranslation& result,
                                 std::string& error) {
    result = {};
    error.clear();
    const auto operation_kind = static_cast<GuestShadowOperation>(instruction.operation);
    const auto replacement_length = instruction.replacement_length
        ? instruction.replacement_length : instruction.instruction_length;
    const auto is_segment_base =
        operation_kind == GuestShadowOperation::read_guest_fs_base ||
        operation_kind == GuestShadowOperation::write_guest_fs_base ||
        operation_kind == GuestShadowOperation::read_guest_gs_base ||
        operation_kind == GuestShadowOperation::write_guest_gs_base;
    if (replacement_length < 5 ||
        site_address > UINTPTR_MAX - replacement_length) {
        error = "invalid guest segment instruction range";
        return false;
    }

    if (is_segment_base) {
        GuestSegmentBaseOperation operation_kind_base = GuestSegmentBaseOperation::none;
        switch (operation_kind) {
            case GuestShadowOperation::read_guest_fs_base:
                operation_kind_base = GuestSegmentBaseOperation::read_fs; break;
            case GuestShadowOperation::write_guest_fs_base:
                operation_kind_base = GuestSegmentBaseOperation::write_fs; break;
            case GuestShadowOperation::read_guest_gs_base:
                operation_kind_base = GuestSegmentBaseOperation::read_gs; break;
            case GuestShadowOperation::write_guest_gs_base:
                operation_kind_base = GuestSegmentBaseOperation::write_gs; break;
            default: break;
        }
        GuestSegmentBasePatch patch{};
        if (replacement_length != instruction.instruction_length) {
            error = "guest segment-base instruction expansion is unsupported";
            return false;
        }
        if (!EmitGuestSegmentBasePatch(operation_kind_base,
                instruction.register_index, instruction.operand_width,
                replacement_length, site_address, thunk_address,
                helper_address, patch)) {
            error = "cannot emit guest segment-base instruction";
            return false;
        }
        result.replacement.assign(patch.replacement.begin(),
            patch.replacement.begin() + patch.replacement_size);
        result.thunk.assign(patch.thunk.begin(), patch.thunk.begin() + patch.thunk_size);
        result.helper_fixup = patch.helper_fixup;
        return true;
    }

    if (operation_kind == GuestShadowOperation::none ||
        operation_kind > GuestShadowOperation::compare_register_memory) {
        error = "invalid guest segment operation";
        return false;
    }
    const bool arithmetic_immediate =
        operation_kind >= GuestShadowOperation::add_imm8 &&
        operation_kind <= GuestShadowOperation::xor_imm32;
    const bool arithmetic_register =
        operation_kind >= GuestShadowOperation::add_register &&
        operation_kind <= GuestShadowOperation::xor_register;
    if ((arithmetic_immediate || arithmetic_register) &&
        instruction.access_width != 8 && instruction.access_width != 16 &&
        instruction.access_width != 32 && instruction.access_width != 64) {
        error = "guest FS/GS arithmetic operation has an invalid operand width";
        return false;
    }
    if (arithmetic_register && instruction.register_index >= 16) {
        error = "guest FS/GS arithmetic operation has an invalid source register";
        return false;
    }
    const bool register_compare =
        operation_kind == GuestShadowOperation::compare_register ||
        operation_kind == GuestShadowOperation::compare_register_memory;
    const bool compare_test_operation =
        operation_kind == GuestShadowOperation::test_imm8 ||
        operation_kind == GuestShadowOperation::test_imm32 ||
        operation_kind == GuestShadowOperation::compare_imm8 ||
        operation_kind == GuestShadowOperation::compare_imm32 ||
        operation_kind == GuestShadowOperation::test_register ||
        register_compare;
    if (compare_test_operation &&
        instruction.access_width != 8 && instruction.access_width != 16 &&
        instruction.access_width != 32 && instruction.access_width != 64) {
        error = "guest FS/GS compare/test operation has an invalid operand width";
        return false;
    }
    if ((operation_kind == GuestShadowOperation::test_imm8 &&
            instruction.access_width != 8) ||
        ((operation_kind == GuestShadowOperation::test_imm32 ||
          operation_kind == GuestShadowOperation::compare_imm32) &&
            instruction.access_width == 8)) {
        error = "guest FS/GS compare/test immediate width does not match its operation";
        return false;
    }
    if ((operation_kind == GuestShadowOperation::test_register ||
         register_compare) &&
        instruction.register_index >= 16) {
        error = "guest FS/GS compare/test operation has an invalid source register";
        return false;
    }
    if (operation_kind == GuestShadowOperation::lock_cmpxchg_memory &&
        ((instruction.access_width != 8 && instruction.access_width != 16 &&
          instruction.access_width != 32 && instruction.access_width != 64) ||
         instruction.register_index >= 16)) {
        error = "guest FS/GS locked CMPXCHG has invalid operand metadata";
        return false;
    }
    const bool unary_memory =
        operation_kind >= GuestShadowOperation::increment_memory &&
        operation_kind <= GuestShadowOperation::negate_memory;
    const bool shift_memory =
        operation_kind >= GuestShadowOperation::shift_immediate &&
        operation_kind <= GuestShadowOperation::shift_cl;
    if ((unary_memory || shift_memory) &&
        instruction.access_width != 8 && instruction.access_width != 16 &&
        instruction.access_width != 32 && instruction.access_width != 64) {
        error = "guest FS/GS unary or shift operation has an invalid operand width";
        return false;
    }
    if (shift_memory && instruction.register_index > 7) {
        error = "guest FS/GS shift operation has an invalid group selector";
        return false;
    }

    if (operation_kind == GuestShadowOperation::gs_addr32_load_qword) {
        auto& code = result.thunk;
        code.insert(code.end(), {0x48, 0x8d, 0x64, 0x24, 0x80,
                                 0x41, 0x53});
        if (!EmitGuestThreadStateLookup(code, helper_address, 14,
                                        result.helper_fixup)) {
            error = "cannot emit GuestThreadState TLS API lookup";
            return false;
        }
        code.insert(code.end(), {
            0x4d, 0x8b, 0xb6, 0x08, 0x00, 0x00, 0x00,
            0x41, 0x89, 0xc3,
            0x4f, 0x8b, 0x34, 0x1e,
            0x41, 0x5b,
            0x48, 0x8d, 0xa4, 0x24, 0x80, 0x00, 0x00, 0x00});
        code.push_back(0xe9);
        const size_t jump_offset = code.size();
        emit32(code, 0);
        int32_t jump_displacement = 0;
        if (code.size() > kGuestTlsThunkStride ||
            code.size() > UINTPTR_MAX - thunk_address ||
            !within_rel32(thunk_address + code.size(),
                site_address + replacement_length, jump_displacement)) {
            error = "guest GS address-size thunk is outside its valid range";
            return false;
        }
        std::memcpy(code.data() + jump_offset, &jump_displacement,
                    sizeof(jump_displacement));
        result.replacement.assign(replacement_length, 0x90);
        result.replacement[0] = 0xe9;
        int32_t site_displacement = 0;
        if (!within_rel32(site_address + 5, thunk_address, site_displacement)) {
            error = "guest GS address-size site cannot reach its thunk";
            return false;
        }
        std::memcpy(result.replacement.data() + 1, &site_displacement,
                    sizeof(site_displacement));
        return true;
    }

    const std::array<unsigned, 7> scratch_candidates{10, 11, 0, 1, 2, 8, 9};
    unsigned scratch = 16;
    for (const auto candidate : scratch_candidates) {
        if (candidate == instruction.register_index ||
            candidate == instruction.base_register ||
            candidate == instruction.index_register ||
            (operation_kind == GuestShadowOperation::shift_cl && candidate == 1)) continue;
        scratch = candidate;
        break;
    }
    if (scratch == 16) {
        error = "no scratch register is available for guest segment instruction";
        return false;
    }
    const unsigned low = scratch & 7;
    const unsigned high = scratch >> 3;
    auto& code = result.thunk;

    // Save the scratch register and keep the SysV red zone intact. The helper
    // lookup preserves guest flags and every other guest register.
    code.insert(code.end(), {0x48, 0x8d, 0x64, 0x24, 0x80});
    code.insert(code.end(), {0x41, static_cast<uint8_t>(0x50 + low)});
    if (!EmitGuestThreadStateLookup(code, helper_address,
            static_cast<uint8_t>(scratch), result.helper_fixup)) {
        error = "cannot emit GuestThreadState TLS API lookup";
        return false;
    }
    code.insert(code.end(), {static_cast<uint8_t>(0x48 | (high << 2) | high), 0x8b,
        static_cast<uint8_t>(0x40 | (low << 3) | low),
        static_cast<uint8_t>(instruction.uses_guest_fs_base ? 0 : 8)});

    if (instruction.compute_effective_address) {
        if (instruction.address_width_bits == 32) {
            // x86 address-size override computes the effective offset modulo
            // 2^32, zero-extends it, then adds the FS/GS base. Preserve the
            // segment base in the thunk frame while using the scratch register
            // for the guest's 32-bit effective-address calculation.
            code.push_back(0x9c); // Preserve guest flags across EA arithmetic.
            code.insert(code.end(), {
                static_cast<uint8_t>(0x48 | (high << 2)), 0x89,
                static_cast<uint8_t>(0x44 | (low << 3)), 0x24, 0x10});
            emit_lea32_effective_address(code, scratch,
                instruction.base_register, instruction.index_register,
                instruction.scale, static_cast<uint32_t>(instruction.displacement));
            code.insert(code.end(), {
                static_cast<uint8_t>(0x48 | (high << 2)), 0x03,
                static_cast<uint8_t>(0x44 | (low << 3)), 0x24, 0x10});
            code.push_back(0x9d); // Restore flags before the guest memory op.
        } else if (instruction.address_width_bits != 64) {
            error = "unsupported guest segment address width";
            return false;
        } else {
            if (instruction.index_register != 0xff) {
                if (instruction.index_register == 4) {
                    error = "RSP cannot be a guest segment address index";
                    return false;
                }
                emit_lea_sum(code, scratch, instruction.index_register, instruction.scale);
            }
            if (instruction.base_register != 0xff) {
                if (instruction.base_register == 4) {
                    emit_lea_rsp_sum(code, scratch);
                    emit_lea_displacement(code, scratch, 136);
                } else {
                    emit_lea_sum(code, scratch, instruction.base_register, 1);
                }
            }
            emit_lea_displacement(code, scratch, instruction.displacement);
        }
    }

    const int32_t memory_displacement = instruction.compute_effective_address
        ? 0 : instruction.displacement;
    if (operation_kind == GuestShadowOperation::test_imm8 ||
        operation_kind == GuestShadowOperation::test_imm32) {
        const bool byte_width = instruction.access_width == 8;
        const bool word_width = instruction.access_width == 16;
        if (word_width) code.push_back(0x66);
        code.push_back(static_cast<uint8_t>(0x40 |
            (instruction.access_width == 64 ? 0x08 : 0) | high));
        code.push_back(byte_width ? 0xf6 : 0xf7);
        code.push_back(static_cast<uint8_t>(0x80 | low));
        emit32(code, static_cast<uint32_t>(memory_displacement));
        if (byte_width) code.push_back(static_cast<uint8_t>(instruction.immediate));
        else if (word_width) {
            code.push_back(static_cast<uint8_t>(instruction.immediate));
            code.push_back(static_cast<uint8_t>(instruction.immediate >> 8));
        } else emit32(code, instruction.immediate);
    } else if (operation_kind == GuestShadowOperation::compare_imm8 ||
               operation_kind == GuestShadowOperation::compare_imm32) {
        const bool byte_width = instruction.access_width == 8;
        const bool word_width = instruction.access_width == 16;
        const bool imm8 = operation_kind == GuestShadowOperation::compare_imm8;
        if (word_width) code.push_back(0x66);
        code.push_back(static_cast<uint8_t>(0x40 |
            (instruction.access_width == 64 ? 0x08 : 0) | high));
        code.push_back(byte_width ? 0x80 : static_cast<uint8_t>(imm8 ? 0x83 : 0x81));
        code.push_back(static_cast<uint8_t>(0xb8 | low));
        emit32(code, static_cast<uint32_t>(memory_displacement));
        if (imm8) code.push_back(static_cast<uint8_t>(instruction.immediate));
        else if (word_width) {
            code.push_back(static_cast<uint8_t>(instruction.immediate));
            code.push_back(static_cast<uint8_t>(instruction.immediate >> 8));
        } else emit32(code, instruction.immediate);
    } else if (operation_kind == GuestShadowOperation::store_imm32 ||
               operation_kind == GuestShadowOperation::store_imm64) {
        const uint8_t rex = operation_kind == GuestShadowOperation::store_imm64
            ? 0x49 : 0x41;
        code.insert(code.end(), {rex, 0xc7, static_cast<uint8_t>(0x80 | low)});
        emit32(code, static_cast<uint32_t>(memory_displacement));
        emit32(code, instruction.immediate);
    } else if (operation_kind == GuestShadowOperation::lock_cmpxchg_dword) {
        const unsigned source = instruction.register_index;
        const unsigned source_low = source & 7;
        const unsigned source_high = source >> 3;
        if (source == 4) {
            code.insert(code.end(), {0x48, 0x8d, 0xa4, 0x24, 0x88, 0, 0, 0});
        }
        code.insert(code.end(), {0xf0,
            static_cast<uint8_t>(0x40 | (source_high << 2) | high),
            0x0f, 0xb1,
            static_cast<uint8_t>(0x80 | (source_low << 3) | low)});
        emit32(code, static_cast<uint32_t>(memory_displacement));
        if (source == 4) {
            code.insert(code.end(), {0x48, 0x8d, 0xa4, 0x24, 0x78, 0xff, 0xff, 0xff});
        }
    } else if (operation_kind == GuestShadowOperation::lock_cmpxchg_memory) {
        const unsigned source = instruction.register_index;
        const unsigned source_low = source & 7;
        const unsigned source_high = source >> 3;
        const bool byte_width = instruction.access_width == 8;
        const bool word_width = instruction.access_width == 16;
        if (source == 4)
            code.insert(code.end(), {0x48, 0x8d, 0xa4, 0x24, 0x88, 0, 0, 0});
        if (word_width) code.push_back(0x66);
        code.push_back(0xf0);
        code.push_back(static_cast<uint8_t>(0x40 |
            (instruction.access_width == 64 ? 0x08 : 0) |
            (source_high << 2) | high));
        code.insert(code.end(), {0x0f, static_cast<uint8_t>(byte_width ? 0xb0 : 0xb1),
            static_cast<uint8_t>(0x80 | (source_low << 3) | low)});
        emit32(code, static_cast<uint32_t>(memory_displacement));
        if (source == 4)
            code.insert(code.end(), {0x48, 0x8d, 0xa4, 0x24, 0x78, 0xff, 0xff, 0xff});
    } else if (operation_kind == GuestShadowOperation::load_qword ||
               operation_kind == GuestShadowOperation::load_dword) {
        const unsigned destination = instruction.register_index;
        const unsigned destination_low = destination & 7;
        const unsigned destination_high = destination >> 3;
        const uint8_t rex_w = operation_kind == GuestShadowOperation::load_qword ? 0x08 : 0;
        code.push_back(static_cast<uint8_t>(0x40 | rex_w |
            (destination_high << 2) | high));
        code.push_back(0x8b);
        code.push_back(static_cast<uint8_t>(0x80 | (destination_low << 3) | low));
        if (low == 4) code.push_back(0x24);
        emit32(code, static_cast<uint32_t>(memory_displacement));
    } else if (operation_kind == GuestShadowOperation::store_qword ||
               operation_kind == GuestShadowOperation::store_dword) {
        const unsigned source = instruction.register_index;
        const unsigned source_low = source & 7;
        const unsigned source_high = source >> 3;
        const uint8_t rex_w = operation_kind == GuestShadowOperation::store_qword ? 0x08 : 0;
        if (source == 4) {
            // The thunk temporarily moved RSP below the guest red zone. Restore
            // the original guest value around MOV [guest address], RSP/ESP.
            code.insert(code.end(), {0x48, 0x8d, 0xa4, 0x24, 0x88, 0, 0, 0});
        }
        code.push_back(static_cast<uint8_t>(0x40 | rex_w | (source_high << 2) | high));
        code.push_back(0x89);
        code.push_back(static_cast<uint8_t>(0x80 | (source_low << 3) | low));
        if (low == 4) code.push_back(0x24);
        emit32(code, static_cast<uint32_t>(memory_displacement));
        if (source == 4) {
            code.insert(code.end(), {0x48, 0x8d, 0xa4, 0x24, 0x78, 0xff, 0xff, 0xff});
        }
    } else if (operation_kind == GuestShadowOperation::load_word) {
        const unsigned destination = instruction.register_index;
        const unsigned destination_low = destination & 7;
        const unsigned destination_high = destination >> 3;
        code.insert(code.end(), {0x66,
            static_cast<uint8_t>(0x40 | (destination_high << 2) | high),
            0x8b, static_cast<uint8_t>(0x80 | (destination_low << 3) | low)});
        if (low == 4) code.push_back(0x24);
        emit32(code, static_cast<uint32_t>(memory_displacement));
    } else if (operation_kind == GuestShadowOperation::load_byte ||
               operation_kind == GuestShadowOperation::store_byte) {
        const unsigned data = instruction.register_index;
        const unsigned data_low = data & 7;
        const unsigned data_high = data >> 3;
        const bool load = operation_kind == GuestShadowOperation::load_byte;
        if (!load && data == 4) {
            // The thunk has moved RSP below the guest red zone. Present the
            // original guest RSP value to a byte store, then restore the thunk
            // frame before the common epilogue.
            code.insert(code.end(), {0x48, 0x8d, 0xa4, 0x24, 0x88, 0, 0, 0});
        }
        code.push_back(static_cast<uint8_t>(0x40 | (data_high << 2) | high));
        code.push_back(load ? 0x8a : 0x88);
        code.push_back(static_cast<uint8_t>(0x80 | (data_low << 3) | low));
        if (low == 4) code.push_back(0x24);
        emit32(code, static_cast<uint32_t>(memory_displacement));
        if (!load && data == 4)
            code.insert(code.end(), {0x48, 0x8d, 0xa4, 0x24, 0x78, 0xff, 0xff, 0xff});
    } else if (operation_kind == GuestShadowOperation::load_zero_extend_byte ||
               operation_kind == GuestShadowOperation::load_zero_extend_word ||
               operation_kind == GuestShadowOperation::load_sign_extend_byte ||
               operation_kind == GuestShadowOperation::load_sign_extend_word ||
               operation_kind == GuestShadowOperation::load_sign_extend_dword) {
        const unsigned destination = instruction.register_index;
        const unsigned destination_low = destination & 7;
        const unsigned destination_high = destination >> 3;
        const bool wide = instruction.operand_width == 64;
        const uint8_t opcode =
            operation_kind == GuestShadowOperation::load_zero_extend_byte ? 0xb6 :
            operation_kind == GuestShadowOperation::load_zero_extend_word ? 0xb7 :
            operation_kind == GuestShadowOperation::load_sign_extend_byte ? 0xbe :
            operation_kind == GuestShadowOperation::load_sign_extend_word ? 0xbf : 0x63;
        if (operation_kind == GuestShadowOperation::load_sign_extend_dword && !wide) {
            error = "MOVSXD shadow destination must be 64-bit";
            return false;
        }
        code.insert(code.end(), {
            static_cast<uint8_t>(0x40 |
                (wide ? 0x08 : 0) |
                (destination_high << 2) | high),
            static_cast<uint8_t>(opcode == 0x63 ? opcode : 0x0f)});
        if (opcode != 0x63) code.push_back(opcode);
        code.push_back(static_cast<uint8_t>(
            0x80 | (destination_low << 3) | low));
        if (low == 4) code.push_back(0x24);
        emit32(code, static_cast<uint32_t>(memory_displacement));
    } else if (operation_kind == GuestShadowOperation::store_word) {
        const unsigned source = instruction.register_index;
        const unsigned source_low = source & 7;
        const unsigned source_high = source >> 3;
        if (source == 4) {
            // The thunk's temporary stack frame changes RSP. Restore the
            // guest value while storing SP, then return to the thunk frame.
            code.insert(code.end(), {0x48, 0x8d, 0xa4, 0x24, 0x88, 0, 0, 0});
        }
        code.insert(code.end(), {0x66,
            static_cast<uint8_t>(0x40 | (source_high << 2) | high), 0x89,
            static_cast<uint8_t>(0x80 | (source_low << 3) | low)});
        if (low == 4) code.push_back(0x24);
        emit32(code, static_cast<uint32_t>(memory_displacement));
        if (source == 4) {
            code.insert(code.end(), {0x48, 0x8d, 0xa4, 0x24, 0x78, 0xff, 0xff, 0xff});
        }
    } else if (operation_kind == GuestShadowOperation::add_imm8 ||
               operation_kind == GuestShadowOperation::add_imm32 ||
               operation_kind == GuestShadowOperation::or_imm8 ||
               operation_kind == GuestShadowOperation::or_imm32 ||
               operation_kind == GuestShadowOperation::and_imm8 ||
               operation_kind == GuestShadowOperation::and_imm32 ||
               operation_kind == GuestShadowOperation::sub_imm8 ||
               operation_kind == GuestShadowOperation::sub_imm32 ||
               operation_kind == GuestShadowOperation::xor_imm8 ||
               operation_kind == GuestShadowOperation::xor_imm32) {
        const bool imm8 = operation_kind == GuestShadowOperation::add_imm8 ||
            operation_kind == GuestShadowOperation::or_imm8 ||
            operation_kind == GuestShadowOperation::and_imm8 ||
            operation_kind == GuestShadowOperation::sub_imm8 ||
            operation_kind == GuestShadowOperation::xor_imm8;
        const uint8_t group =
            operation_kind == GuestShadowOperation::add_imm8 ||
            operation_kind == GuestShadowOperation::add_imm32 ? 0 :
            operation_kind == GuestShadowOperation::or_imm8 ||
            operation_kind == GuestShadowOperation::or_imm32 ? 1 :
            operation_kind == GuestShadowOperation::and_imm8 ||
            operation_kind == GuestShadowOperation::and_imm32 ? 4 :
            operation_kind == GuestShadowOperation::sub_imm8 ||
            operation_kind == GuestShadowOperation::sub_imm32 ? 5 : 6;
        const bool byte_width = instruction.access_width == 8;
        const bool word_width = instruction.access_width == 16;
        if (word_width) code.push_back(0x66);
        const uint8_t rex = static_cast<uint8_t>(0x40 |
            (instruction.access_width == 64 ? 0x08 : 0) | high);
        code.insert(code.end(), {rex,
            static_cast<uint8_t>(byte_width ? 0x80 : imm8 ? 0x83 : 0x81),
            static_cast<uint8_t>(0x80 | (group << 3) | low)});
        emit32(code, static_cast<uint32_t>(memory_displacement));
        if (imm8 || byte_width)
            code.push_back(static_cast<uint8_t>(instruction.immediate));
        else if (word_width) {
            code.push_back(static_cast<uint8_t>(instruction.immediate));
            code.push_back(static_cast<uint8_t>(instruction.immediate >> 8));
        } else emit32(code, instruction.immediate);
    } else if (operation_kind == GuestShadowOperation::add_register ||
               operation_kind == GuestShadowOperation::or_register ||
               operation_kind == GuestShadowOperation::and_register ||
               operation_kind == GuestShadowOperation::sub_register ||
               operation_kind == GuestShadowOperation::xor_register) {
        const unsigned source = instruction.register_index;
        const unsigned source_low = source & 7;
        const unsigned source_high = source >> 3;
        const bool byte_width = instruction.access_width == 8;
        const bool word_width = instruction.access_width == 16;
        const uint8_t opcode =
            operation_kind == GuestShadowOperation::add_register ? (byte_width ? 0x00 : 0x01) :
            operation_kind == GuestShadowOperation::or_register ? (byte_width ? 0x08 : 0x09) :
            operation_kind == GuestShadowOperation::and_register ? (byte_width ? 0x20 : 0x21) :
            operation_kind == GuestShadowOperation::sub_register ? (byte_width ? 0x28 : 0x29) :
                (byte_width ? 0x30 : 0x31);
        if (source == 4)
            code.insert(code.end(), {0x48, 0x8d, 0xa4, 0x24, 0x88, 0, 0, 0});
        if (word_width) code.push_back(0x66);
        code.insert(code.end(), {
            static_cast<uint8_t>(0x40 |
                (instruction.access_width == 64 ? 0x08 : 0) |
                (source_high << 2) | high),
            opcode,
            static_cast<uint8_t>(0x80 | (source_low << 3) | low)});
        emit32(code, static_cast<uint32_t>(memory_displacement));
        if (source == 4)
            code.insert(code.end(), {0x48, 0x8d, 0xa4, 0x24, 0x78, 0xff, 0xff, 0xff});
    } else if (unary_memory) {
        const bool byte_width = instruction.access_width == 8;
        const bool word_width = instruction.access_width == 16;
        const bool increment = operation_kind == GuestShadowOperation::increment_memory;
        const bool decrement = operation_kind == GuestShadowOperation::decrement_memory;
        const bool bitwise_not = operation_kind == GuestShadowOperation::bitwise_not_memory;
        const uint8_t group = increment ? 0 : decrement ? 1 : bitwise_not ? 2 : 3;
        if (word_width) code.push_back(0x66);
        // The ModRM.reg field is an opcode extension, not a GPR. Only REX.B
        // extends the scratch base register; setting REX.R would corrupt the
        // group selector on encodings that honor it.
        code.push_back(static_cast<uint8_t>(0x40 |
            (instruction.access_width == 64 ? 0x08 : 0) | high));
        code.push_back(byte_width
            ? static_cast<uint8_t>((increment || decrement) ? 0xfe : 0xf6)
            : static_cast<uint8_t>((increment || decrement) ? 0xff : 0xf7));
        code.push_back(static_cast<uint8_t>(0x80 | (group << 3) | low));
        if (low == 4) code.push_back(0x24);
        emit32(code, static_cast<uint32_t>(memory_displacement));
    } else if (shift_memory) {
        const bool byte_width = instruction.access_width == 8;
        const bool word_width = instruction.access_width == 16;
        const bool immediate_count = operation_kind == GuestShadowOperation::shift_immediate;
        const bool implicit_one = operation_kind == GuestShadowOperation::shift_one;
        if (word_width) code.push_back(0x66);
        // Shift groups also occupy ModRM.reg; extend only the memory base.
        code.push_back(static_cast<uint8_t>(0x40 |
            (instruction.access_width == 64 ? 0x08 : 0) | high));
        code.push_back(immediate_count
            ? static_cast<uint8_t>(byte_width ? 0xc0 : 0xc1)
            : implicit_one
                ? static_cast<uint8_t>(byte_width ? 0xd0 : 0xd1)
                : static_cast<uint8_t>(byte_width ? 0xd2 : 0xd3));
        code.push_back(static_cast<uint8_t>(0x80 |
            (instruction.register_index << 3) | low));
        if (low == 4) code.push_back(0x24);
        emit32(code, static_cast<uint32_t>(memory_displacement));
        if (immediate_count) code.push_back(static_cast<uint8_t>(instruction.immediate));
    } else if (register_compare ||
               operation_kind == GuestShadowOperation::test_register) {
        const unsigned source = instruction.register_index;
        const unsigned source_low = source & 7;
        const unsigned source_high = source >> 3;
        const bool byte_width = instruction.access_width == 8;
        const bool word_width = instruction.access_width == 16;
        if (word_width) code.push_back(0x66);
        const uint8_t rex_w = instruction.access_width == 64 ? 0x08 : 0;
        code.push_back(static_cast<uint8_t>(0x40 | rex_w |
            (source_high << 2) | high));
        code.push_back(operation_kind == GuestShadowOperation::compare_register
            ? static_cast<uint8_t>(byte_width ? 0x38 : 0x39)
            : operation_kind == GuestShadowOperation::compare_register_memory
                ? static_cast<uint8_t>(byte_width ? 0x3a : 0x3b)
                : static_cast<uint8_t>(byte_width ? 0x84 : 0x85));
        code.push_back(static_cast<uint8_t>(0x80 | (source_low << 3) | low));
        if (low == 4) code.push_back(0x24);
        emit32(code, static_cast<uint32_t>(memory_displacement));
    } else if (operation_kind == GuestShadowOperation::push_qword) {
        code.insert(code.end(), {static_cast<uint8_t>(0x48 | (high << 2) | high),
            0x8b, static_cast<uint8_t>(0x80 | (low << 3) | low)});
        if (low == 4) code.push_back(0x24);
        emit32(code, static_cast<uint32_t>(memory_displacement));
        code.push_back(static_cast<uint8_t>(0x48 | (high << 2)));
        code.push_back(0x89);
        code.push_back(static_cast<uint8_t>(0x84 | (low << 3)));
        code.push_back(0x24);
        emit32(code, 128);
    } else {
        error = "guest segment operation has no shared emitter";
        return false;
    }

    if (operation_kind == GuestShadowOperation::push_qword) {
        code.insert(code.end(), {0x41, static_cast<uint8_t>(0x58 + low),
            0x48, 0x8d, 0xa4, 0x24, 0x78, 0x00, 0x00, 0x00});
    } else {
        code.insert(code.end(), {0x41, static_cast<uint8_t>(0x58 + low),
            0x48, 0x8d, 0xa4, 0x24, 0x80, 0x00, 0x00, 0x00});
    }
    code.push_back(0xe9);
    const size_t jump_displacement_offset = code.size();
    emit32(code, 0);
    int32_t jump_displacement = 0;
    if (code.size() > UINTPTR_MAX - thunk_address) {
        error = "guest segment thunk address overflows";
        return false;
    }
    const uintptr_t jump_end = thunk_address + code.size();
    if (code.size() > kGuestTlsThunkStride ||
        !within_rel32(jump_end, site_address + replacement_length,
                      jump_displacement)) {
        error = "guest segment thunk is outside its valid range";
        return false;
    }
    std::memcpy(code.data() + jump_displacement_offset, &jump_displacement,
                sizeof(jump_displacement));

    result.replacement.assign(replacement_length, 0x90);
    result.replacement[0] = 0xe9;
    int32_t site_displacement = 0;
    if (!within_rel32(site_address + 5, thunk_address, site_displacement)) {
        error = "guest segment site cannot reach its thunk";
        return false;
    }
    std::memcpy(result.replacement.data() + 1, &site_displacement,
                sizeof(site_displacement));
    return true;
}

} // namespace winand::guest
