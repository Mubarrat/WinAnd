#include "winand/guest_instruction_decoder.h"

#include <Zydis/Zydis.h>

#include <algorithm>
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

} // namespace

std::vector<DecodedInstruction> DecodeGuestCode(std::span<const uint8_t> bytes,
                                                uint64_t guest_base) {
    if (bytes.size() > std::numeric_limits<uint64_t>::max() - guest_base) {
        std::ostringstream message;
        message << "x86-64 guest code range at 0x" << std::hex << guest_base
                << " overflows its address space";
        throw DecodeError(message.str());
    }

    ZydisDecoder decoder{};
    const auto init_status = ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64,
                                              ZYDIS_STACK_WIDTH_64);
    if (!ZYAN_SUCCESS(init_status)) throw make_decode_error(guest_base, init_status);

    std::vector<DecodedInstruction> result;
    size_t offset = 0;
    while (offset < bytes.size()) {
        DecodedInstruction decoded{};
        const uint64_t address = guest_base + offset;
        ZydisDecodedInstruction instruction{};
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT]{};
        const auto status = ZydisDecoderDecodeFull(
            &decoder, bytes.data() + offset, bytes.size() - offset,
            &instruction, operands);
        if (!ZYAN_SUCCESS(status))
            throw make_decode_error(address, status,
                bytes.subspan(offset, (std::min)(bytes.size() - offset, size_t{15})));
        if (!instruction.length || instruction.length > decoded.bytes.size() ||
            instruction.length > bytes.size() - offset)
            throw DecodeError("x86-64 decoder returned an invalid instruction length");

        decoded.guest_address = address;
        decoded.length = instruction.length;
        std::copy_n(bytes.data() + offset, decoded.length, decoded.bytes.data());
        decoded.is_syscall = instruction.mnemonic == ZYDIS_MNEMONIC_SYSCALL;
        decoded.is_ud2 = instruction.mnemonic == ZYDIS_MNEMONIC_UD2;
        decoded.is_segment_base_instruction =
            is_segment_base_instruction(instruction.mnemonic);

        for (uint8_t index = 0; index < instruction.operand_count; ++index) {
            const auto& operand = operands[index];
            if (operand.type == ZYDIS_OPERAND_TYPE_MEMORY) {
                if (operand.mem.segment == ZYDIS_REGISTER_FS ||
                    operand.mem.segment == ZYDIS_REGISTER_GS) {
                    uint8_t segment_prefix_offset = decoded.length;
                    for (uint8_t prefix = 0; prefix < instruction.raw.prefix_count; ++prefix) {
                        if (instruction.raw.prefixes[prefix].value ==
                            (operand.mem.segment == ZYDIS_REGISTER_FS ? 0x64 : 0x65)) {
                            segment_prefix_offset = prefix;
                        }
                    }
                    decoded.segment_accesses.push_back({
                        operand.mem.segment == ZYDIS_REGISTER_FS
                            ? SegmentRegister::fs : SegmentRegister::gs,
                        index,
                        (operand.actions & ZYDIS_OPERAND_ACTION_READ) != 0,
                        (operand.actions & ZYDIS_OPERAND_ACTION_WRITE) != 0,
                        operand.size,
                        operand.mem.base == ZYDIS_REGISTER_NONE &&
                            operand.mem.index == ZYDIS_REGISTER_NONE &&
                            operand.mem.disp.has_displacement,
                        operand.mem.disp.value,
                        instruction.raw.disp.offset,
                        static_cast<uint8_t>(instruction.raw.disp.size / 8),
                        segment_prefix_offset});
                }
            }
            if (!decoded.direct_control_flow_target && is_control_flow(instruction.meta.category) &&
                operand.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && operand.imm.is_relative) {
                ZyanU64 target = 0;
                if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&instruction, &operand, address, &target)))
                    decoded.direct_control_flow_target = target;
            }
        }

        result.push_back(std::move(decoded));
        offset += instruction.length;
    }
    return result;
}

DecodedInstruction DecodeGuestInstruction(std::span<const uint8_t> bytes,
                                           uint64_t guest_address) {
    auto decoded = DecodeGuestCode(bytes, guest_address);
    if (decoded.size() != 1 || decoded.front().length != bytes.size())
        throw DecodeError("guest translation site does not contain exactly one instruction");
    return std::move(decoded.front());
}

} // namespace winand::guest
