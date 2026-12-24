#include "winand/guest_instruction_decoder.h"

#include <Zydis/Zydis.h>
#include "winand/guest_syscall_instruction.h"

#include <algorithm>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace winand::guest {
namespace {

bool is_control_flow(ZydisInstructionCategory category) {
    return category == ZYDIS_CATEGORY_CALL || category == ZYDIS_CATEGORY_COND_BR ||
           category == ZYDIS_CATEGORY_UNCOND_BR;
}

bool is_segment_base_instruction(ZydisMnemonic mnemonic) {
    switch (mnemonic) {
        case ZYDIS_MNEMONIC_RDFSBASE:
        case ZYDIS_MNEMONIC_RDGSBASE:
        case ZYDIS_MNEMONIC_WRFSBASE:
        case ZYDIS_MNEMONIC_WRGSBASE:
        case ZYDIS_MNEMONIC_SWAPGS:
            return true;
        default:
            return false;
    }
}

std::optional<uint8_t> guest_gpr_index(ZydisRegister reg) {
    switch (ZydisRegisterGetClass(reg)) {
        case ZYDIS_REGCLASS_GPR8:
        case ZYDIS_REGCLASS_GPR16:
        case ZYDIS_REGCLASS_GPR32:
        case ZYDIS_REGCLASS_GPR64:
            break;
        default:
            return std::nullopt;
    }
    const auto index = ZydisRegisterGetId(reg);
    if (index < 0 || index >= 16) return std::nullopt;
    return static_cast<uint8_t>(index);
}

DecodeError make_decode_error(uint64_t address, ZyanStatus status,
                              std::span<const uint8_t> remaining = {}) {
    std::ostringstream message;
    message << "cannot decode x86-64 guest instruction at 0x" << std::hex << address
            << " (Zydis status 0x" << status << ')';
    if (!remaining.empty()) {
        message << " bytes=";
        const auto count = (std::min)(remaining.size(), size_t{15});
        for (size_t index = 0; index < count; ++index) {
            if (index) message << ' ';
            message.width(2);
            message.fill('0');
            message << std::hex << static_cast<unsigned>(remaining[index]);
        }
    }
    return DecodeError(message.str());
}

DecodedInstruction decode_one(ZydisDecoder& decoder, std::span<const uint8_t> bytes,
                              uint64_t address) {
    DecodedInstruction decoded{};
    ZydisDecodedInstruction instruction{};
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT]{};
    const auto status = ZydisDecoderDecodeFull(
        &decoder, bytes.data(), bytes.size(), &instruction, operands);
    if (!ZYAN_SUCCESS(status))
        throw make_decode_error(address, status, bytes);
    if (!instruction.length || instruction.length > decoded.bytes.size() ||
        instruction.length > bytes.size())
        throw DecodeError("x86-64 decoder returned an invalid instruction length");

    decoded.guest_address = address;
    decoded.length = instruction.length;
    std::copy_n(bytes.data(), decoded.length, decoded.bytes.data());
    decoded.is_syscall = instruction.mnemonic == ZYDIS_MNEMONIC_SYSCALL;
    const char* mnemonic_name = ZydisMnemonicGetString(instruction.mnemonic);
    decoded.is_software_interrupt = mnemonic_name &&
        IsGuestSoftwareInterruptMnemonic(mnemonic_name);
    decoded.is_guest_system_transition = mnemonic_name &&
        IsGuestSystemTransitionMnemonic(mnemonic_name);
    decoded.is_ud2 = instruction.mnemonic == ZYDIS_MNEMONIC_UD2;
    decoded.is_segment_base_instruction =
        is_segment_base_instruction(instruction.mnemonic);
    switch (instruction.mnemonic) {
        case ZYDIS_MNEMONIC_RDFSBASE:
            decoded.segment_base_operation = GuestSegmentBaseOperation::read_fs;
            break;
        case ZYDIS_MNEMONIC_WRFSBASE:
            decoded.segment_base_operation = GuestSegmentBaseOperation::write_fs;
            break;
        case ZYDIS_MNEMONIC_RDGSBASE:
            decoded.segment_base_operation = GuestSegmentBaseOperation::read_gs;
            break;
        case ZYDIS_MNEMONIC_WRGSBASE:
            decoded.segment_base_operation = GuestSegmentBaseOperation::write_gs;
            break;
        case ZYDIS_MNEMONIC_SWAPGS:
            decoded.segment_base_operation = GuestSegmentBaseOperation::swap_gs;
            break;
        default:
            break;
    }
    if (decoded.segment_base_operation != GuestSegmentBaseOperation::none &&
        decoded.segment_base_operation != GuestSegmentBaseOperation::swap_gs) {
        if (instruction.operand_count == 0 ||
            operands[0].type != ZYDIS_OPERAND_TYPE_REGISTER) {
            throw DecodeError("invalid guest segment-base register operand");
        }
        const auto reg = guest_gpr_index(operands[0].reg.value);
        if (!reg) throw DecodeError("unsupported guest segment-base register");
        decoded.segment_base_register = *reg;
        decoded.segment_base_width = static_cast<uint8_t>(operands[0].size);
    }
    decoded.is_call = instruction.meta.category == ZYDIS_CATEGORY_CALL;
    decoded.is_far_control_flow = instruction.meta.branch_type ==
        ZYDIS_BRANCH_TYPE_FAR;
    decoded.is_conditional_branch = instruction.meta.category == ZYDIS_CATEGORY_COND_BR;
    decoded.address_width_bits = static_cast<uint8_t>(instruction.address_width);
    decoded.opcode = instruction.opcode;
    decoded.is_loop_branch = decoded.is_conditional_branch &&
        instruction.opcode >= 0xe0 && instruction.opcode <= 0xe3;
    if (decoded.is_conditional_branch) {
        // Jcc encodes its condition in the low opcode nibble for both short
        // (70-7f) and near (0f 80-8f) forms. LOOP/JRCXZ-family branches are
        // identified separately by their E0-E3 opcodes and address width.
        const auto opcode = instruction.opcode;
        if ((opcode >= 0x70 && opcode <= 0x7f) ||
            (opcode >= 0x80 && opcode <= 0x8f)) {
            decoded.has_condition_code = true;
            decoded.condition_code = static_cast<uint8_t>(opcode & 0x0f);
        }
    }
    decoded.is_unconditional_branch = instruction.meta.category == ZYDIS_CATEGORY_UNCOND_BR;
    decoded.is_return = instruction.meta.category == ZYDIS_CATEGORY_RET;
    decoded.is_indirect_branch = false;

    for (uint8_t index = 0; index < instruction.operand_count; ++index) {
        const auto& operand = operands[index];
        if (operand.type == ZYDIS_OPERAND_TYPE_REGISTER &&
            (operand.reg.value == ZYDIS_REGISTER_FS ||
             operand.reg.value == ZYDIS_REGISTER_GS)) {
            decoded.is_host_segment_selector_access = true;
        }
        if (operand.type == ZYDIS_OPERAND_TYPE_MEMORY) {
            if (operand.mem.base == ZYDIS_REGISTER_RIP ||
                operand.mem.base == ZYDIS_REGISTER_EIP) {
                ZyanU64 target = 0;
                if (instruction.raw.disp.size == 0 ||
                    !ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(
                        &instruction, &operand, address, &target))) {
                    throw DecodeError("cannot resolve x86-64 RIP-relative memory reference");
                }
                decoded.pc_relative_references.push_back({
                    instruction.raw.disp.offset,
                    static_cast<uint8_t>(instruction.raw.disp.size / 8),
                    target,
                    false});
            }
            if (instruction.mnemonic != ZYDIS_MNEMONIC_LEA &&
                (operand.mem.segment == ZYDIS_REGISTER_FS ||
                 operand.mem.segment == ZYDIS_REGISTER_GS)) {
                uint8_t segment_prefix_offset = decoded.length;
                for (uint8_t prefix = 0; prefix < instruction.raw.prefix_count; ++prefix) {
                    if (instruction.raw.prefixes[prefix].value ==
                        (operand.mem.segment == ZYDIS_REGISTER_FS ? 0x64 : 0x65)) {
                        segment_prefix_offset = prefix;
                    }
                }
                SegmentMemoryAccess access{
                    operand.mem.segment == ZYDIS_REGISTER_FS
                        ? SegmentRegister::fs : SegmentRegister::gs,
                    index,
                    (operand.actions & ZYDIS_OPERAND_ACTION_READ) != 0,
                    (operand.actions & (ZYDIS_OPERAND_ACTION_WRITE |
                        ZYDIS_OPERAND_ACTION_CONDWRITE)) != 0,
                    operand.size,
                    operand.mem.base == ZYDIS_REGISTER_NONE &&
                        operand.mem.index == ZYDIS_REGISTER_NONE &&
                        operand.mem.disp.has_displacement,
                    operand.mem.disp.value,
                    instruction.raw.disp.offset,
                    static_cast<uint8_t>(instruction.raw.disp.size / 8),
                    segment_prefix_offset,
                    static_cast<uint8_t>(instruction.address_width)};
                if (const auto base = guest_gpr_index(operand.mem.base))
                    access.base_register = *base;
                access.instruction_pointer_relative =
                    operand.mem.base == ZYDIS_REGISTER_RIP ||
                    operand.mem.base == ZYDIS_REGISTER_EIP;
                if (const auto index_register = guest_gpr_index(operand.mem.index))
                    access.index_register = *index_register;
                access.scale = static_cast<uint8_t>(operand.mem.scale);
                if (instruction.mnemonic == ZYDIS_MNEMONIC_MOV &&
                    instruction.operand_count >= 2) {
                    const uint8_t data_index = index == 0 ? 1 : 0;
                    const auto& data_operand = operands[data_index];
                    if (data_operand.type == ZYDIS_OPERAND_TYPE_REGISTER) {
                        if (const auto data_register = guest_gpr_index(data_operand.reg.value)) {
                            access.data_register = *data_register;
                            access.data_register_size_bits = data_operand.size;
                            access.plain_move = true;
                            access.data_register_is_high_byte =
                                data_operand.reg.value == ZYDIS_REGISTER_AH ||
                                data_operand.reg.value == ZYDIS_REGISTER_CH ||
                                data_operand.reg.value == ZYDIS_REGISTER_DH ||
                                data_operand.reg.value == ZYDIS_REGISTER_BH;
                        }
                    }
                }
                if ((instruction.mnemonic == ZYDIS_MNEMONIC_MOVZX ||
                     instruction.mnemonic == ZYDIS_MNEMONIC_MOVSX ||
                     instruction.mnemonic == ZYDIS_MNEMONIC_MOVSXD) &&
                    instruction.operand_count >= 2) {
                    const uint8_t data_index = index == 0 ? 1 : 0;
                    const auto& data_operand = operands[data_index];
                    if (data_operand.type == ZYDIS_OPERAND_TYPE_REGISTER) {
                        if (const auto data_register = guest_gpr_index(data_operand.reg.value)) {
                            access.data_register = *data_register;
                            access.data_register_size_bits = data_operand.size;
                            access.zero_extend_load =
                                instruction.mnemonic == ZYDIS_MNEMONIC_MOVZX;
                            access.sign_extend_load =
                                instruction.mnemonic == ZYDIS_MNEMONIC_MOVSX ||
                                instruction.mnemonic == ZYDIS_MNEMONIC_MOVSXD;
                        }
                    }
                }
                if (instruction.mnemonic == ZYDIS_MNEMONIC_CMPXCHG &&
                    instruction.operand_count >= 2 &&
                    (instruction.attributes & ZYDIS_ATTRIB_HAS_LOCK)) {
                    const uint8_t data_index = index == 0 ? 1 : 0;
                    const auto& data_operand = operands[data_index];
                    if (data_operand.type == ZYDIS_OPERAND_TYPE_REGISTER) {
                        if (const auto data_register = guest_gpr_index(data_operand.reg.value)) {
                            access.data_register = *data_register;
                            access.data_register_size_bits = data_operand.size;
                            access.locked_compare_exchange = true;
                        }
                    }
                }
                decoded.segment_accesses.push_back(access);
            }
        }
        if (!decoded.direct_control_flow_target && is_control_flow(instruction.meta.category) &&
            operand.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && operand.imm.is_relative) {
            ZyanU64 target = 0;
            if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&instruction, &operand, address, &target))) {
                decoded.direct_control_flow_target = target;
                decoded.pc_relative_references.push_back({
                    instruction.raw.imm[0].offset,
                    static_cast<uint8_t>(instruction.raw.imm[0].size / 8),
                    target,
                    true});
            }
        }
    }
    if (decoded.segment_accesses.empty()) {
        for (uint8_t prefix = 0; prefix < instruction.raw.prefix_count; ++prefix) {
            const auto value = instruction.raw.prefixes[prefix].value;
            if (value == 0x64 || value == 0x65) {
                decoded.has_ignored_fs_gs_override = true;
                break;
            }
        }
    }
    if ((decoded.is_call || decoded.is_unconditional_branch) &&
        !decoded.direct_control_flow_target) {
        decoded.is_indirect_branch = true;
        if (instruction.operand_count == 0)
            throw DecodeError("indirect guest branch has no target operand");
        const auto& target = operands[0];
        IndirectControlFlowOperand decoded_target{};
        decoded_target.operand_index = 0;
        if (target.type == ZYDIS_OPERAND_TYPE_REGISTER) {
            const auto reg = guest_gpr_index(target.reg.value);
            if (!reg) throw DecodeError("unsupported indirect guest branch register");
            decoded_target.register_index = *reg;
        } else if (target.type == ZYDIS_OPERAND_TYPE_MEMORY) {
            decoded_target.is_memory = true;
            decoded_target.address_width_bits =
                static_cast<uint8_t>(instruction.address_width);
            decoded_target.displacement = target.mem.disp.has_displacement
                ? target.mem.disp.value : 0;
            decoded_target.displacement_offset = instruction.raw.disp.offset;
            decoded_target.displacement_size =
                static_cast<uint8_t>(instruction.raw.disp.size / 8);
            if (const auto base = guest_gpr_index(target.mem.base))
                decoded_target.base_register = *base;
            if (const auto index = guest_gpr_index(target.mem.index))
                decoded_target.index_register = *index;
            decoded_target.scale = decoded_target.index_register == 0xff
                ? 1 : static_cast<uint8_t>(target.mem.scale);
            decoded_target.instruction_pointer_relative =
                target.mem.base == ZYDIS_REGISTER_RIP ||
                target.mem.base == ZYDIS_REGISTER_EIP;
            if (target.mem.segment == ZYDIS_REGISTER_FS)
                decoded_target.segment_override = SegmentRegister::fs;
            else if (target.mem.segment == ZYDIS_REGISTER_GS)
                decoded_target.segment_override = SegmentRegister::gs;
        } else {
            throw DecodeError("unsupported indirect guest branch target operand");
        }
        decoded.indirect_control_flow_operand = decoded_target;
    }
    return decoded;
}

ZydisDecoder make_decoder(uint64_t guest_base, size_t size) {
    if (size > std::numeric_limits<uint64_t>::max() - guest_base) {
        std::ostringstream message;
        message << "x86-64 guest code range at 0x" << std::hex << guest_base
                << " overflows its address space";
        throw DecodeError(message.str());
    }
    ZydisDecoder decoder{};
    const auto status = ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64,
                                          ZYDIS_STACK_WIDTH_64);
    if (!ZYAN_SUCCESS(status)) throw make_decode_error(guest_base, status);
    return decoder;
}

} // namespace

std::vector<DecodedInstruction> DecodeGuestCode(std::span<const uint8_t> bytes,
                                                uint64_t guest_base) {
    ZydisDecoder decoder = make_decoder(guest_base, bytes.size());

    std::vector<DecodedInstruction> result;
    size_t offset = 0;
    while (offset < bytes.size()) {
        const uint64_t address = guest_base + offset;
        result.push_back(decode_one(decoder, bytes.subspan(offset), address));
        offset += result.back().length;
    }
    return result;
}

void ValidateGuestControlFlowTargets(
        std::span<const DecodedInstruction> instructions, uint64_t guest_base,
        size_t code_size, bool allow_external_transfers) {
    if (instructions.empty() || !code_size ||
        code_size > std::numeric_limits<uint64_t>::max() - guest_base)
        throw DecodeError("invalid decoded guest control-flow range");

    const uint64_t range_end = guest_base + code_size;
    uint64_t expected_address = guest_base;
    std::vector<uint64_t> boundaries;
    boundaries.reserve(instructions.size());
    for (const auto& instruction : instructions) {
        if (!instruction.length || instruction.guest_address != expected_address ||
            instruction.length > range_end - expected_address)
            throw DecodeError("decoded guest instructions do not cover one contiguous range");
        boundaries.push_back(instruction.guest_address);
        expected_address += instruction.length;
    }
    if (expected_address != range_end)
        throw DecodeError("decoded guest instructions do not cover the complete range");

    for (const auto& instruction : instructions) {
        if (!instruction.direct_control_flow_target) continue;
        const uint64_t target = *instruction.direct_control_flow_target;
        const bool external_target = target < guest_base || target >= range_end;
        if (allow_external_transfers && external_target &&
            instruction.is_conditional_branch && !instruction.has_condition_code &&
            !instruction.is_loop_branch)
            throw std::runtime_error(
                "external conditional branch has no WUGE condition dispatcher");
        const bool dispatchable_external_branch = instruction.is_call ||
            (instruction.is_conditional_branch &&
                (instruction.has_condition_code || instruction.is_loop_branch)) ||
            (instruction.is_unconditional_branch && !instruction.is_indirect_branch);
        if (allow_external_transfers && dispatchable_external_branch && external_target)
            continue;
        if (target < guest_base || target >= range_end ||
            !std::binary_search(boundaries.begin(), boundaries.end(), target)) {
            std::ostringstream message;
            message << "direct guest control-flow target 0x" << std::hex << target
                    << " from 0x" << instruction.guest_address
                    << " is outside the decoded range or not an instruction boundary";
            throw DecodeError(message.str());
        }
    }
}

DecodedInstruction DecodeGuestInstruction(std::span<const uint8_t> bytes,
                                           uint64_t guest_address) {
    ZydisDecoder decoder = make_decoder(guest_address, bytes.size());
    auto decoded = decode_one(decoder, bytes, guest_address);
    if (decoded.length != bytes.size()) {
        std::ostringstream message;
        message << "guest translation site at 0x" << std::hex << guest_address
                << " contains multiple instructions (first length=" << std::dec
                << static_cast<unsigned>(decoded.length) << ", supplied bytes=";
        for (size_t index = 0; index < bytes.size(); ++index) {
            if (index) message << ' ';
            message << std::hex << std::setw(2) << std::setfill('0')
                    << static_cast<unsigned>(bytes[index]);
        }
        message << ')';
        throw DecodeError(message.str());
    }
    return decoded;
}

} // namespace winand::guest
