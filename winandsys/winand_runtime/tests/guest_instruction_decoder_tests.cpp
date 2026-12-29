#include "winand/guest_instruction_decoder.h"
#include "winand/guest_segment_base_thunk.h"
#include "winand/guest_instruction_translation.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

void decodes_instruction_boundaries_and_guest_sensitive_operations() {
    constexpr std::array<uint8_t, 26> code{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x88, 0x00, 0x00, 0x00, // mov rax, fs:[0x88]
        0x65, 0x48, 0x8b, 0x04, 0x25, 0x28, 0x00, 0x00, 0x00, // mov rax, gs:[0x28]
        0x0f, 0x05,                                           // syscall
        0xe8, 0x00, 0x00, 0x00, 0x00,                         // call next
        0x90};                                                 // nop
    constexpr uint64_t base = 0x10000000;
    const auto decoded = winand::guest::DecodeGuestCode(code, base);
    require(decoded.size() == 5, "decoder instruction count mismatch");
    require(decoded[0].guest_address == base && decoded[0].length == 9 &&
            decoded[0].segment_accesses.size() == 1 &&
            !decoded[0].has_ignored_fs_gs_override &&
            decoded[0].segment_accesses[0].segment == winand::guest::SegmentRegister::fs &&
            decoded[0].segment_accesses[0].reads && !decoded[0].segment_accesses[0].writes,
            "FS load decode mismatch");
    require(decoded[1].guest_address == base + 9 && decoded[1].length == 9 &&
            decoded[1].segment_accesses.size() == 1 &&
            decoded[1].segment_accesses[0].segment == winand::guest::SegmentRegister::gs,
            "GS load decode mismatch");
    require(decoded[2].guest_address == base + 18 && decoded[2].length == 2 &&
            decoded[2].is_syscall, "syscall decode mismatch");
    require(decoded[3].guest_address == base + 20 && decoded[3].length == 5 &&
            decoded[3].direct_control_flow_target == base + 25 &&
            !decoded[3].is_indirect_branch &&
            decoded[3].pc_relative_references.size() == 1 &&
            decoded[3].pc_relative_references[0].displacement_offset == 1 &&
            decoded[3].pc_relative_references[0].displacement_size == 4 &&
            decoded[3].pc_relative_references[0].target == base + 25 &&
            decoded[3].pc_relative_references[0].control_flow,
            "relative call target mismatch");
    require(decoded[4].guest_address == base + 25 && decoded[4].length == 1 &&
            decoded[4].segment_accesses.empty(), "final instruction boundary mismatch");

    constexpr std::array<uint8_t, 2> ud2{0x0f, 0x0b};
    const auto decoded_ud2 = winand::guest::DecodeGuestInstruction(ud2, base + 0x40);
    require(decoded_ud2.is_ud2 && !decoded_ud2.is_syscall,
            "prepared syscall trap decode mismatch");
}

void preserves_ignored_segment_override_prefixes() {
    for (const std::array<uint8_t, 2> code : {
            std::array<uint8_t, 2>{0x64, 0x90}, // FS-prefixed NOP
            std::array<uint8_t, 2>{0x65, 0x90}}) { // GS-prefixed NOP
        const auto decoded = winand::guest::DecodeGuestCode(code, 0x1000);
        require(decoded.size() == 1 && decoded[0].has_ignored_fs_gs_override &&
                decoded[0].segment_accesses.empty(),
                "ignored FS/GS override prefix was not identified");
        winand::guest::GuestInstructionSemantics semantics{};
        std::string error;
        require(winand::guest::ClassifyGuestInstruction(decoded[0], semantics, error) &&
                semantics.kind == winand::guest::GuestInstructionKind::ordinary,
                "architecturally ignored segment prefix was rejected");
        winand::guest::GuestSegmentTranslation emitted{};
        require(winand::guest::EmitGuestInstruction(decoded[0], semantics,
                0x1000, 0x2000, 0, emitted, error) &&
                emitted.replacement == std::vector<uint8_t>(code.begin(), code.end()),
                "ignored segment prefix was not preserved byte-for-byte");
    }

    // LEA computes the effective offset without reading through the segment.
    for (const std::array<uint8_t, 4> lea : {
            std::array<uint8_t, 4>{0x64, 0x48, 0x8d, 0x00},
            std::array<uint8_t, 4>{0x65, 0x48, 0x8d, 0x00}}) {
        const auto decoded = winand::guest::DecodeGuestCode(lea, 0x1100);
        require(decoded.size() == 1 && decoded[0].has_ignored_fs_gs_override &&
                decoded[0].segment_accesses.empty(),
                "FS/GS override on LEA was treated as a guest memory access");
        winand::guest::GuestInstructionSemantics semantics{};
        std::string error;
        winand::guest::GuestSegmentTranslation emitted{};
        require(winand::guest::ClassifyGuestInstruction(decoded[0], semantics, error) &&
                semantics.kind == winand::guest::GuestInstructionKind::ordinary &&
                winand::guest::EmitGuestInstruction(decoded[0], semantics,
                    0x1100, 0x2100, 0, emitted, error) &&
                emitted.replacement == std::vector<uint8_t>(lea.begin(), lea.end()),
                "FS/GS override on LEA was not preserved byte-for-byte");
    }
}

void identifies_indirect_calls_and_jumps_without_targets() {
    constexpr uint64_t base = 0x18000000;
    constexpr std::array<uint8_t, 4> code{
        0xff, 0xd0, // call rax
        0xff, 0xe0  // jmp rax
    };
    const auto decoded = winand::guest::DecodeGuestCode(code, base);
    require(decoded.size() == 2 && decoded[0].is_call &&
            decoded[0].is_indirect_branch && !decoded[0].direct_control_flow_target &&
            decoded[0].indirect_control_flow_operand &&
            !decoded[0].indirect_control_flow_operand->is_memory &&
            decoded[0].indirect_control_flow_operand->register_index == 0 &&
            decoded[1].is_unconditional_branch && decoded[1].is_indirect_branch &&
            !decoded[1].direct_control_flow_target &&
            decoded[1].indirect_control_flow_operand &&
            decoded[1].indirect_control_flow_operand->register_index == 0,
            "indirect call/jump register targets were not decoded");
}

void decodes_indirect_memory_control_flow_targets() {
    constexpr uint64_t base = 0x18000000;
    constexpr std::array<uint8_t, 8> code{
        0x65, 0xff, 0x14, 0x25, 0xd8, 0x01, 0x00, 0x00}; // call gs:[0x1d8]
    const auto decoded = winand::guest::DecodeGuestCode(code, base);
    require(decoded.size() == 1 && decoded[0].is_call &&
            decoded[0].is_indirect_branch &&
            decoded[0].indirect_control_flow_operand,
            "GS indirect call target was not decoded");
    const auto& target = *decoded[0].indirect_control_flow_operand;
    require(target.is_memory && target.base_register == 0xff &&
            target.index_register == 0xff && target.scale == 1 &&
            target.address_width_bits == 64 &&
            target.segment_override == winand::guest::SegmentRegister::gs &&
            target.displacement == 0x1d8 && target.displacement_offset == 4 &&
            target.displacement_size == 4 && !target.instruction_pointer_relative,
            "GS indirect call effective address was decoded incorrectly");
}

struct TargetReadFixture {
    uint64_t expected_address;
    uint64_t target;
    bool readable = true;
};

bool read_indirect_target(uint64_t guest_address, uint64_t& target, void* context) {
    const auto& fixture = *static_cast<const TargetReadFixture*>(context);
    if (!fixture.readable || guest_address != fixture.expected_address) return false;
    target = fixture.target;
    return true;
}

void resolves_indirect_targets_with_guest_register_and_segment_state() {
    using namespace winand::guest;
    GuestRegisterContext registers{};
    uint64_t target = 0;
    std::string error;

    constexpr uint64_t register_call_pc = 0x10000000;
    constexpr std::array<uint8_t, 2> register_call{0xff, 0xd0}; // call rax
    const auto decoded_register_call = DecodeGuestInstruction(
        register_call, register_call_pc);
    registers.general[0] = 0x7fff12345678;
    require(ResolveGuestIndirectBranchTarget(decoded_register_call, registers,
                0, 0, nullptr, nullptr, target, error) &&
            target == registers.general[0],
            "register indirect call did not resolve from guest register state");

    constexpr uint64_t gs_call_pc = 0x11000000;
    constexpr std::array<uint8_t, 8> gs_call{
        0x65, 0xff, 0x14, 0x25, 0xd8, 0x01, 0x00, 0x00};
    const auto decoded_gs_call = DecodeGuestInstruction(gs_call, gs_call_pc);
    TargetReadFixture gs_fixture{0x1001d8, 0x7fff00112233};
    require(ResolveGuestIndirectBranchTarget(decoded_gs_call, registers,
                0, 0x100000, read_indirect_target, &gs_fixture, target, error) &&
            target == gs_fixture.target,
            "GS indirect call did not use the guest GS base");

    auto stale_gs_metadata = decoded_gs_call;
    stale_gs_metadata.indirect_control_flow_operand->displacement += 8;
    require(!ResolveGuestIndirectBranchTarget(stale_gs_metadata, registers,
                0, 0x100000, read_indirect_target, &gs_fixture, target, error) &&
            target == 0 && !error.empty(),
            "indirect-call target resolution trusted stale operand metadata");

    constexpr uint64_t addr32_call_pc = 0x12000000;
    constexpr std::array<uint8_t, 6> fs_addr32_call{
        0x67, 0x64, 0xff, 0x54, 0x4b, 0x10}; // call fs:[ebx+ecx*2+0x10]
    const auto decoded_addr32_call = DecodeGuestInstruction(
        fs_addr32_call, addr32_call_pc);
    registers.general[3] = 0xfffffff0;
    registers.general[1] = 0x18;
    TargetReadFixture addr32_fixture{0x1030, 0x7fff44556677};
    require(ResolveGuestIndirectBranchTarget(decoded_addr32_call, registers,
                0x1000, 0, read_indirect_target, &addr32_fixture, target, error) &&
            target == addr32_fixture.target,
            "32-bit FS indirect-call addressing did not wrap before adding FS base");

    constexpr uint64_t rip_call_pc = 0x13000000;
    constexpr std::array<uint8_t, 6> rip_call{
        0xff, 0x15, 0x20, 0, 0, 0}; // call qword ptr [rip+0x20]
    const auto decoded_rip_call = DecodeGuestInstruction(rip_call, rip_call_pc);
    TargetReadFixture rip_fixture{rip_call_pc + rip_call.size() + 0x20,
                                  0x7fff8899aabb};
    require(ResolveGuestIndirectBranchTarget(decoded_rip_call, registers,
                0, 0, read_indirect_target, &rip_fixture, target, error) &&
            target == rip_fixture.target,
            "RIP-relative indirect call did not use the guest instruction address");

    gs_fixture.readable = false;
    require(!ResolveGuestIndirectBranchTarget(decoded_gs_call, registers,
                0, 0x100000, read_indirect_target, &gs_fixture, target, error) &&
            target == 0 && !error.empty(),
            "unreadable indirect-call target was not rejected");

    constexpr uint64_t rip_jump_pc = 0x14000000;
    constexpr std::array<uint8_t, 6> rip_jump{
        0xff, 0x25, 0x3a, 0, 0, 0}; // jmp qword ptr [rip+0x3a]
    const auto decoded_rip_jump = DecodeGuestInstruction(rip_jump, rip_jump_pc);
    TargetReadFixture rip_jump_fixture{rip_jump_pc + rip_jump.size() + 0x3a,
                                        0x7fff1234abcd};
    require(decoded_rip_jump.is_unconditional_branch &&
            decoded_rip_jump.is_indirect_branch &&
            ResolveGuestIndirectBranchTarget(decoded_rip_jump, registers,
                0, 0, read_indirect_target, &rip_jump_fixture, target, error) &&
            target == rip_jump_fixture.target,
            "RIP-relative indirect JMP did not resolve its guest GOT slot");

    constexpr uint64_t sib_jump_pc = 0x15000000;
    constexpr std::array<uint8_t, 4> sib_jump{
        0xff, 0x64, 0xc8, 0x20}; // jmp [rax+rcx*8+0x20]
    const auto decoded_sib_jump = DecodeGuestInstruction(sib_jump, sib_jump_pc);
    registers.general[0] = 0x200000;
    registers.general[1] = 3;
    TargetReadFixture sib_jump_fixture{0x200038, 0x7fff5678abcd};
    require(ResolveGuestIndirectBranchTarget(decoded_sib_jump, registers,
                0, 0, read_indirect_target, &sib_jump_fixture, target, error) &&
            target == sib_jump_fixture.target,
            "SIB indirect JMP did not resolve its base/index/scale address");
}

void decodes_rip_relative_memory_targets() {
    constexpr uint64_t base = 0x10000000;
    constexpr std::array<uint8_t, 7> code{
        0x8b, 0x05, 0x1a, 0x00, 0x00, 0x00, // mov eax, [rip+0x1a]
        0xc3};
    const auto decoded = winand::guest::DecodeGuestCode(code, base);
    require(decoded.size() == 2 && decoded[0].pc_relative_references.size() == 1,
            "RIP-relative memory reference was not decoded");
    const auto& reference = decoded[0].pc_relative_references[0];
    require(reference.displacement_offset == 2 && reference.displacement_size == 4 &&
            reference.target == base + 32 && !reference.control_flow,
            "RIP-relative memory target mismatch");
}

void decodes_segmented_register_indexed_mov_operands() {
    constexpr uint64_t base = 0x20000000;
    constexpr std::array<uint8_t, 7> code{
        0x65, 0x48, 0x8b, 0x44, 0x48, 0x08, 0xc3};
    const auto decoded = winand::guest::DecodeGuestCode(code, base);
    require(decoded.size() == 2 && decoded[0].segment_accesses.size() == 1,
            "indexed GS memory operand was not decoded");
    const auto& access = decoded[0].segment_accesses[0];
    require(access.segment == winand::guest::SegmentRegister::gs &&
            access.base_register == 0 && access.index_register == 1 &&
            access.scale == 2 && access.displacement == 8 &&
            access.address_width_bits == 64 && access.plain_move &&
            access.data_register == 0 && access.data_register_size_bits == 64 &&
            access.reads && !access.writes,
            "indexed GS MOV semantics were decoded incorrectly");
}

void translates_byte_and_sign_extending_guest_segment_moves() {
    using namespace winand::guest;
    struct Fixture final {
        std::vector<uint8_t> bytes;
        GuestShadowOperation expected;
        uint16_t source_width;
        uint16_t destination_width;
    };
    const std::array fixtures{
        Fixture{{0x65, 0x8a, 0x00}, GuestShadowOperation::load_byte, 8, 0},
        Fixture{{0x65, 0x88, 0x08}, GuestShadowOperation::store_byte, 8, 0},
        Fixture{{0x65, 0x66, 0x8b, 0x00},
            GuestShadowOperation::load_word, 16, 0},
        Fixture{{0x65, 0x0f, 0xb6, 0x00},
            GuestShadowOperation::load_zero_extend_byte, 8, 32},
        Fixture{{0x65, 0x48, 0x0f, 0xbe, 0x00},
            GuestShadowOperation::load_sign_extend_byte, 8, 64},
        Fixture{{0x65, 0x48, 0x0f, 0xbf, 0x00},
            GuestShadowOperation::load_sign_extend_word, 16, 64},
        Fixture{{0x65, 0x48, 0x63, 0x00},
            GuestShadowOperation::load_sign_extend_dword, 32, 64},
    };

    for (const auto& fixture : fixtures) {
        const auto decoded = DecodeGuestCode(fixture.bytes, 0x30000000);
        require(decoded.size() == 1 && decoded.front().segment_accesses.size() == 1,
            "guest segment move fixture did not decode as one memory operation");
        const auto& access = decoded.front().segment_accesses.front();
        require(access.size_bits == fixture.source_width,
            "guest segment move source width was decoded incorrectly");

        GuestInstructionSemantics semantics{};
        std::string error;
        require(ClassifyGuestInstruction(decoded.front(), semantics, error) &&
                semantics.kind == GuestInstructionKind::segment &&
                static_cast<GuestShadowOperation>(semantics.segment.operation) ==
                    fixture.expected,
            error.empty() ? "guest segment move was classified incorrectly" : error.c_str());
        if (fixture.destination_width)
            require(semantics.segment.operand_width == fixture.destination_width,
                "guest segment move destination width was lost");

        GuestSegmentTranslation emitted{};
        require(EmitGuestInstruction(decoded.front(), semantics,
                0x30000000, 0x30001000, 0, emitted, error) &&
                emitted.replacement.size() == semantics.segment.replacement_length &&
                !emitted.thunk.empty() && emitted.thunk.size() <= kGuestTlsThunkStride,
            error.empty() ? "guest segment move thunk was not emitted" : error.c_str());
    }

    constexpr std::array<uint8_t, 3> high_byte_store{0x65, 0x88, 0x20};
    const auto high_byte = DecodeGuestCode(high_byte_store, 0x30002000);
    GuestInstructionSemantics rejected{};
    std::string error;
    require(high_byte.front().segment_accesses.front().data_register_is_high_byte &&
            !ClassifyGuestInstruction(high_byte.front(), rejected, error) &&
            !error.empty(),
        "legacy high-byte register encoding was incorrectly admitted through a REX thunk");

    constexpr std::array<uint8_t, 3> high_byte_load{0x65, 0x8a, 0x20};
    const auto high_byte_read = DecodeGuestCode(high_byte_load, 0x30003000);
    error.clear();
    require(high_byte_read.front().segment_accesses.front().data_register_is_high_byte &&
            !ClassifyGuestInstruction(high_byte_read.front(), rejected, error) &&
            !error.empty(),
        "legacy high-byte load was incorrectly admitted through a REX thunk");
}

void emits_based_indexed_fs_gs_immediate_and_register_operations() {
    using namespace winand::guest;
    auto contains_bytes = [](const std::vector<uint8_t>& code,
                             std::span<const uint8_t> expected) {
        return std::search(code.begin(), code.end(), expected.begin(),
                           expected.end()) != code.end();
    };
    auto emit = [](std::span<const uint8_t> bytes, uint64_t guest_site,
                   GuestShadowInstruction& semantic) {
        const auto decoded = DecodeGuestInstruction(bytes, guest_site);
        std::string error;
        if (!TranslateGuestSegmentInstruction(decoded, semantic, error)) {
            std::cerr << std::hex << guest_site << ": " << error << '\n';
            std::exit(1);
        }
        GuestSegmentTranslation emitted{};
        require(EmitGuestSegmentInstruction(semantic, guest_site,
                    guest_site + 0x10000, 0, emitted, error),
                "based/indexed FS/GS operation did not emit a thunk");
        require(emitted.replacement.size() >= 5 && !emitted.thunk.empty() &&
                emitted.thunk.size() <= kGuestTlsThunkStride,
                "based/indexed FS/GS thunk has an invalid extent");
        return emitted;
    };

    constexpr std::array<uint8_t, 10> store_imm64{
        0x64, 0x48, 0xc7, 0x44, 0x48, 0x08,
        0x78, 0x56, 0x34, 0x12};
    GuestShadowInstruction semantic{};
    std::string error;
    auto emitted = emit(store_imm64, 0x10000000, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::store_imm64) &&
            semantic.compute_effective_address && semantic.base_register == 0 &&
            semantic.index_register == 1 && semantic.scale == 2 &&
            semantic.displacement == 8 && emitted.replacement[0] == 0xe9,
            "indexed FS immediate qword store mismatch");

    constexpr std::array<uint8_t, 10> test_imm32{
        0x65, 0x48, 0xf7, 0x44, 0x48, 0x08,
        0x78, 0x56, 0x34, 0x12};
    emitted = emit(test_imm32, 0x10001000, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::test_imm32) &&
            semantic.access_width == 64 && semantic.compute_effective_address,
            "indexed GS immediate TEST mismatch");

    constexpr std::array<uint8_t, 7> compare_imm8{
        0x65, 0x48, 0x83, 0x7c, 0x48, 0x08, 0x08};
    emitted = emit(compare_imm8, 0x10002000, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::compare_imm8) &&
            semantic.immediate == 8 && semantic.compute_effective_address,
            "indexed GS sign-extended CMP imm8 mismatch");

    constexpr std::array<uint8_t, 10> compare_imm32{
        0x64, 0x48, 0x81, 0x7c, 0x48, 0x08,
        0x78, 0x56, 0x34, 0x12};
    emitted = emit(compare_imm32, 0x10003000, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::compare_imm32) &&
            semantic.immediate == 0x12345678 && semantic.compute_effective_address,
            "indexed FS CMP imm32 mismatch");

    constexpr std::array<uint8_t, 6> compare_register{
        0x64, 0x48, 0x39, 0x4c, 0x48, 0x08};
    emitted = emit(compare_register, 0x10004000, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::compare_register) &&
            semantic.register_index == 1 && semantic.compute_effective_address,
            "indexed FS CMP register mismatch");

    constexpr std::array<uint8_t, 6> compare_register_memory{
        0x64, 0x48, 0x3b, 0x4c, 0x48, 0x08};
    emitted = emit(compare_register_memory, 0x10004100, semantic);
    constexpr std::array<uint8_t, 3> cmp_rcx_memory{0x49, 0x3b, 0x8a};
    require(semantic.operation == static_cast<uint8_t>(
                GuestShadowOperation::compare_register_memory) &&
            semantic.register_index == 1 && semantic.compute_effective_address &&
            contains_bytes(emitted.thunk, cmp_rcx_memory),
            "indexed FS CMP reversed the register and memory operands");

    constexpr std::array<uint8_t, 6> test_register{
        0x65, 0x4c, 0x85, 0x4c, 0x48, 0x08};
    emitted = emit(test_register, 0x10005000, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::test_register) &&
            semantic.register_index == 9 && semantic.compute_effective_address,
            "indexed GS TEST extended register mismatch");

    constexpr std::array<uint8_t, 7> add_imm8{
        0x64, 0x48, 0x83, 0x44, 0x48, 0x08, 0x7f};
    emitted = emit(add_imm8, 0x10006100, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::add_imm8) &&
            semantic.access_width == 64 && semantic.immediate == 0x7f &&
            semantic.compute_effective_address,
            "indexed FS ADD sign-extended imm8 mismatch");
    constexpr std::array<uint8_t, 8> add_imm8_encoding{
        0x49, 0x83, 0x82, 0, 0, 0, 0, 0x7f};
    require(contains_bytes(emitted.thunk, add_imm8_encoding),
            "ADD imm8 shadow operation encoding mismatch");

    constexpr std::array<uint8_t, 10> sub_imm32{
        0x65, 0x48, 0x81, 0x6c, 0x48, 0x08,
        0x78, 0x56, 0x34, 0x12};
    emitted = emit(sub_imm32, 0x10006200, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::sub_imm32) &&
            semantic.access_width == 64 && semantic.immediate == 0x12345678 &&
            semantic.compute_effective_address,
            "indexed GS SUB imm32 mismatch");
    constexpr std::array<uint8_t, 11> sub_imm32_encoding{
        0x49, 0x81, 0xaa, 0, 0, 0, 0, 0x78, 0x56, 0x34, 0x12};
    require(contains_bytes(emitted.thunk, sub_imm32_encoding),
            "SUB imm32 shadow operation encoding mismatch");

    constexpr std::array<uint8_t, 6> or_imm8{
        0x64, 0x83, 0x4c, 0x48, 0x08, 0x7f};
    emitted = emit(or_imm8, 0x10006300, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::or_imm8) &&
            semantic.access_width == 32 && semantic.immediate == 0x7f,
            "indexed FS OR imm8 mismatch");
    constexpr std::array<uint8_t, 8> or_imm8_encoding{
        0x41, 0x83, 0x8a, 0, 0, 0, 0, 0x7f};
    require(contains_bytes(emitted.thunk, or_imm8_encoding),
            "OR imm8 shadow operation encoding mismatch");

    constexpr std::array<uint8_t, 9> and_imm32{
        0x65, 0x81, 0x64, 0x48, 0x08,
        0x78, 0x56, 0x34, 0x12};
    emitted = emit(and_imm32, 0x10006400, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::and_imm32) &&
            semantic.access_width == 32 && semantic.immediate == 0x12345678,
            "indexed GS AND imm32 mismatch");
    constexpr std::array<uint8_t, 11> and_imm32_encoding{
        0x41, 0x81, 0xa2, 0, 0, 0, 0, 0x78, 0x56, 0x34, 0x12};
    require(contains_bytes(emitted.thunk, and_imm32_encoding),
            "AND imm32 shadow operation encoding mismatch");

    constexpr std::array<uint8_t, 6> xor_register{
        0x64, 0x48, 0x31, 0x4c, 0x48, 0x08};
    emitted = emit(xor_register, 0x10006500, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::xor_register) &&
            semantic.register_index == 1 && semantic.access_width == 64 &&
            semantic.compute_effective_address,
            "indexed FS XOR register mismatch");
    constexpr std::array<uint8_t, 7> xor_register_encoding{
        0x49, 0x31, 0x8a, 0, 0, 0, 0};
    require(contains_bytes(emitted.thunk, xor_register_encoding),
            "XOR register shadow operation encoding mismatch");

    constexpr std::array<uint8_t, 6> or_register{
        0x65, 0x48, 0x09, 0x4c, 0x48, 0x08};
    emitted = emit(or_register, 0x10006580, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::or_register) &&
            semantic.register_index == 1 && semantic.access_width == 64,
            "indexed GS OR register mismatch");

    constexpr std::array<uint8_t, 5> and_register{
        0x64, 0x21, 0x4c, 0x48, 0x08};
    emitted = emit(and_register, 0x100065c0, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::and_register) &&
            semantic.register_index == 1 && semantic.access_width == 32,
            "indexed FS AND register mismatch");

    constexpr std::array<uint8_t, 6> add_extended_register{
        0x65, 0x4d, 0x01, 0x4c, 0x48, 0x08};
    emitted = emit(add_extended_register, 0x10006600, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::add_register) &&
            semantic.register_index == 9 && semantic.access_width == 64,
            "indexed GS ADD extended register mismatch");
    constexpr std::array<uint8_t, 7> add_register_encoding{
        0x4d, 0x01, 0x8a, 0, 0, 0, 0};
    require(contains_bytes(emitted.thunk, add_register_encoding),
            "ADD extended-register shadow operation encoding mismatch");

    constexpr std::array<uint8_t, 6> sub_rsp_register{
        0x65, 0x48, 0x29, 0x64, 0x48, 0x08};
    emitted = emit(sub_rsp_register, 0x10006700, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::sub_register) &&
            semantic.register_index == 4 && semantic.access_width == 64,
            "indexed GS SUB guest RSP source mismatch");
    constexpr std::array<uint8_t, 7> sub_rsp_encoding{
        0x49, 0x29, 0xa2, 0, 0, 0, 0};
    require(contains_bytes(emitted.thunk, sub_rsp_encoding),
            "SUB guest-RSP shadow operation encoding mismatch");

    constexpr std::array<uint8_t, 8> addr32_add_imm8{
        0x67, 0x64, 0x48, 0x83, 0x44, 0xb7, 0x10, 0x7f};
    emitted = emit(addr32_add_imm8, 0x10006780, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::add_imm8) &&
            semantic.address_width_bits == 32 && semantic.access_width == 64 &&
            semantic.base_register == 7 && semantic.index_register == 6 &&
            semantic.scale == 4 && semantic.displacement == 0x10,
            "32-bit address-size indexed FS ADD mismatch");

    // Unary memory operations retain their ModRM group and operand width.
    constexpr std::array<uint8_t, 6> inc_qword{
        0x65, 0x48, 0xff, 0x44, 0x48, 0x08};
    emitted = emit(inc_qword, 0x10006790, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::increment_memory) &&
            semantic.access_width == 64 && semantic.compute_effective_address,
            "indexed GS INC qword classification mismatch");
    constexpr std::array<uint8_t, 7> inc_qword_encoding{
        0x49, 0xff, 0x82, 0, 0, 0, 0};
    require(contains_bytes(emitted.thunk, inc_qword_encoding),
            "INC qword shadow encoding mismatch");

    constexpr std::array<uint8_t, 5> dec_dword{
        0x64, 0xff, 0x4c, 0x48, 0x08};
    const auto dec_decoded = DecodeGuestInstruction(dec_dword, 0x100067a0);
    require(TranslateGuestSegmentInstruction(dec_decoded, semantic, error) &&
            semantic.operation == static_cast<uint8_t>(GuestShadowOperation::decrement_memory) &&
            semantic.access_width == 32,
            "indexed FS DEC dword classification mismatch");
    require(EmitGuestSegmentInstruction(semantic, 0x100067a0, 0x100167a0,
                0, emitted, error), "DEC dword shadow emission failed");

    constexpr std::array<uint8_t, 5> not_byte{
        0x64, 0xf6, 0x54, 0x48, 0x08};
    const auto not_decoded = DecodeGuestInstruction(not_byte, 0x100067b0);
    require(TranslateGuestSegmentInstruction(not_decoded, semantic, error) &&
            semantic.operation == static_cast<uint8_t>(GuestShadowOperation::bitwise_not_memory) &&
            semantic.access_width == 8,
            "indexed FS NOT byte classification mismatch");
    require(EmitGuestSegmentInstruction(semantic, 0x100067b0, 0x100167b0,
                0, emitted, error), "NOT byte shadow emission failed");

    constexpr std::array<uint8_t, 6> neg_word{
        0x65, 0x66, 0xf7, 0x5c, 0x48, 0x08};
    const auto neg_decoded = DecodeGuestInstruction(neg_word, 0x100067c0);
    require(TranslateGuestSegmentInstruction(neg_decoded, semantic, error) &&
            semantic.operation == static_cast<uint8_t>(GuestShadowOperation::negate_memory) &&
            semantic.access_width == 16,
            "indexed GS NEG word classification mismatch");
    require(EmitGuestSegmentInstruction(semantic, 0x100067c0, 0x100167c0,
                0, emitted, error), "NEG word shadow emission failed");

    // All three x86 shift-count forms share one group-preserving operation.
    constexpr std::array<uint8_t, 7> shl_imm_qword{
        0x65, 0x48, 0xc1, 0x64, 0x48, 0x08, 0x03};
    emitted = emit(shl_imm_qword, 0x100067d0, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::shift_immediate) &&
            semantic.register_index == 4 && semantic.immediate == 3 &&
            semantic.access_width == 64,
            "indexed GS SHL immediate classification mismatch");
    constexpr std::array<uint8_t, 8> shl_imm_encoding{
        0x49, 0xc1, 0xa2, 0, 0, 0, 0, 0x03};
    require(contains_bytes(emitted.thunk, shl_imm_encoding),
            "SHL immediate shadow encoding mismatch");

    constexpr std::array<uint8_t, 5> shr_one_dword{
        0x64, 0xd1, 0x6c, 0x48, 0x08};
    emitted = emit(shr_one_dword, 0x100067e0, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::shift_one) &&
            semantic.register_index == 5 && semantic.access_width == 32,
            "indexed FS SHR-one classification mismatch");

    constexpr std::array<uint8_t, 6> sar_cl_qword{
        0x65, 0x48, 0xd3, 0x7c, 0x48, 0x08};
    emitted = emit(sar_cl_qword, 0x100067f0, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::shift_cl) &&
            semantic.register_index == 7 && semantic.access_width == 64,
            "indexed GS SAR-CL classification mismatch");
    constexpr std::array<uint8_t, 7> sar_cl_encoding{
        0x49, 0xd3, 0xba, 0, 0, 0, 0};
    require(contains_bytes(emitted.thunk, sar_cl_encoding),
            "SAR CL shadow encoding mismatch");

    constexpr std::array<uint8_t, 6> rol_imm_byte{
        0x64, 0xc0, 0x44, 0x48, 0x08, 0x02};
    const auto rol_decoded = DecodeGuestInstruction(rol_imm_byte, 0x10006800);
    require(TranslateGuestSegmentInstruction(rol_decoded, semantic, error) &&
            semantic.operation == static_cast<uint8_t>(GuestShadowOperation::shift_immediate) &&
            semantic.register_index == 0 && semantic.access_width == 8 &&
            semantic.immediate == 2,
            "indexed FS ROL byte immediate classification mismatch");
    require(EmitGuestSegmentInstruction(semantic, 0x10006800, 0x10016800,
                0, emitted, error), "ROL byte immediate shadow emission failed");

    constexpr std::array<uint8_t, 7> locked_add{
        0x64, 0xf0, 0x48, 0x01, 0x4c, 0x48, 0x08};
    const auto locked_decoded = DecodeGuestInstruction(locked_add, 0x10006800);
    std::string locked_error;
    require(!TranslateGuestSegmentInstruction(locked_decoded, semantic, locked_error) &&
            !locked_error.empty(),
            "LOCK-prefixed FS arithmetic was admitted as a non-atomic thunk");

    auto invalid_arithmetic = semantic;
    invalid_arithmetic.operation = static_cast<uint8_t>(GuestShadowOperation::add_register);
    invalid_arithmetic.instruction_length = 5;
    invalid_arithmetic.replacement_length = 5;
    invalid_arithmetic.uses_guest_fs_base = true;
    invalid_arithmetic.access_width = 24;
    invalid_arithmetic.register_index = 1;
    GuestSegmentTranslation invalid_emission{};
    std::string invalid_error;
    require(!EmitGuestSegmentInstruction(invalid_arithmetic, 0x10006900,
                0x10007900, 0, invalid_emission, invalid_error) &&
            !invalid_error.empty(),
            "arithmetic thunk emitter accepted an invalid operand width");
    invalid_arithmetic.access_width = 64;
    invalid_arithmetic.register_index = 16;
    invalid_error.clear();
    require(!EmitGuestSegmentInstruction(invalid_arithmetic, 0x10006900,
                0x10007900, 0, invalid_emission, invalid_error) &&
            !invalid_error.empty(),
            "arithmetic thunk emitter accepted an invalid source register");

    constexpr std::array<uint8_t, 10> address32_store_imm32{
        0x67, 0x64, 0xc7, 0x44, 0xb7, 0x10,
        0x78, 0x56, 0x34, 0x12};
    emitted = emit(address32_store_imm32, 0x10006000, semantic);
    require(semantic.operation == static_cast<uint8_t>(GuestShadowOperation::store_imm32) &&
            semantic.address_width_bits == 32 && semantic.base_register == 7 &&
            semantic.index_register == 6 && semantic.scale == 4 &&
            semantic.displacement == 0x10 && semantic.compute_effective_address,
            "32-bit address-size indexed FS immediate store mismatch");
}

void translates_byte_and_word_fs_gs_integer_operations() {
    using namespace winand::guest;
    struct Fixture final {
        std::vector<uint8_t> bytes;
        GuestShadowOperation operation;
        uint8_t width;
        std::vector<uint8_t> expected;
    };
    const std::array<Fixture, 10> fixtures{{
        {{0x64, 0x00, 0x44, 0x48, 0x08},
            GuestShadowOperation::add_register, 8,
            {0x41, 0x00, 0x82, 0, 0, 0, 0}},
        {{0x65, 0x66, 0x29, 0x54, 0x48, 0x08},
            GuestShadowOperation::sub_register, 16,
            {0x66, 0x41, 0x29, 0x92, 0, 0, 0, 0}},
        {{0x64, 0x80, 0x44, 0x48, 0x08, 0x7f},
            GuestShadowOperation::add_imm8, 8,
            {0x41, 0x80, 0x82, 0, 0, 0, 0, 0x7f}},
        {{0x65, 0x66, 0x81, 0x74, 0x48, 0x08, 0x34, 0x12},
            GuestShadowOperation::xor_imm32, 16,
            {0x66, 0x41, 0x81, 0xb2, 0, 0, 0, 0, 0x34, 0x12}},
        {{0x64, 0xf6, 0x44, 0x48, 0x08, 0xaa},
            GuestShadowOperation::test_imm8, 8,
            {0x41, 0xf6, 0x82, 0, 0, 0, 0, 0xaa}},
        {{0x65, 0x66, 0xf7, 0x44, 0x48, 0x08, 0x34, 0x12},
            GuestShadowOperation::test_imm32, 16,
            {0x66, 0x41, 0xf7, 0x82, 0, 0, 0, 0, 0x34, 0x12}},
        {{0x64, 0x80, 0x7c, 0x48, 0x08, 0x7f},
            GuestShadowOperation::compare_imm8, 8,
            {0x41, 0x80, 0xba, 0, 0, 0, 0, 0x7f}},
        {{0x65, 0x66, 0x81, 0x7c, 0x48, 0x08, 0x34, 0x12},
            GuestShadowOperation::compare_imm32, 16,
            {0x66, 0x41, 0x81, 0xba, 0, 0, 0, 0, 0x34, 0x12}},
        {{0x64, 0x38, 0x4c, 0x48, 0x08},
            GuestShadowOperation::compare_register, 8,
            {0x41, 0x38, 0x8a, 0, 0, 0, 0}},
        {{0x65, 0x66, 0x85, 0x54, 0x48, 0x08},
            GuestShadowOperation::test_register, 16,
            {0x66, 0x41, 0x85, 0x92, 0, 0, 0, 0}},
    }};

    for (const auto& fixture : fixtures) {
        const auto decoded = DecodeGuestInstruction(fixture.bytes, 0x40000000);
        GuestShadowInstruction semantic{};
        std::string error;
        require(TranslateGuestSegmentInstruction(decoded, semantic, error),
            error.empty() ? "byte/word FS/GS operation was not classified" : error.c_str());
        require(static_cast<GuestShadowOperation>(semantic.operation) == fixture.operation &&
                semantic.access_width == fixture.width && semantic.compute_effective_address,
            "byte/word FS/GS operation semantics were not preserved");
        GuestSegmentTranslation emitted{};
        require(EmitGuestSegmentInstruction(semantic, 0x40000000,
                    0x40010000, 0, emitted, error),
            error.empty() ? "byte/word FS/GS operation did not emit" : error.c_str());
        require(std::search(emitted.thunk.begin(), emitted.thunk.end(),
                    fixture.expected.begin(), fixture.expected.end()) != emitted.thunk.end(),
            "byte/word FS/GS operation emitted an incorrect machine encoding");
        require(emitted.thunk.size() <= kGuestTlsThunkStride,
            "byte/word FS/GS operation exceeded its thunk slot");
    }

    constexpr std::array<uint8_t, 3> high_byte_cmp{0x64, 0x38, 0x20};
    const auto high_byte = DecodeGuestInstruction(high_byte_cmp, 0x40001000);
    GuestShadowInstruction rejected{};
    std::string error;
    require(!TranslateGuestSegmentInstruction(high_byte, rejected, error) &&
            error.find("high-byte") != std::string::npos,
        "legacy high-byte CMP register was incorrectly admitted");
}

void translates_locked_fs_gs_cmpxchg_for_all_integer_widths() {
    using namespace winand::guest;
    struct Fixture {
        std::vector<uint8_t> bytes;
        uint8_t width;
        std::vector<uint8_t> expected;
    };
    const std::array<Fixture, 4> fixtures{{
        {{0x64, 0xf0, 0x0f, 0xb0, 0x54, 0x48, 0x08}, 8,
            {0xf0, 0x41, 0x0f, 0xb0, 0x92, 0, 0, 0, 0}},
        {{0x65, 0x66, 0xf0, 0x0f, 0xb1, 0x54, 0x48, 0x08}, 16,
            {0x66, 0xf0, 0x41, 0x0f, 0xb1, 0x92, 0, 0, 0, 0}},
        {{0x65, 0xf0, 0x0f, 0xb1, 0x54, 0x48, 0x08}, 32,
            {0xf0, 0x41, 0x0f, 0xb1, 0x92, 0, 0, 0, 0}},
        {{0x65, 0xf0, 0x48, 0x0f, 0xb1, 0x54, 0x48, 0x08}, 64,
            {0xf0, 0x49, 0x0f, 0xb1, 0x92, 0, 0, 0, 0}},
    }};
    for (const auto& fixture : fixtures) {
        const auto decoded = DecodeGuestInstruction(fixture.bytes, 0x51000000);
        GuestShadowInstruction semantic{};
        std::string error;
        require(TranslateGuestSegmentInstruction(decoded, semantic, error),
            error.empty() ? "locked FS/GS CMPXCHG was not classified" : error.c_str());
        require(static_cast<GuestShadowOperation>(semantic.operation) ==
                    GuestShadowOperation::lock_cmpxchg_memory &&
                semantic.access_width == fixture.width && semantic.register_index == 2 &&
                semantic.compute_effective_address,
            "locked FS/GS CMPXCHG semantics were not preserved");
        GuestSegmentTranslation emitted{};
        require(EmitGuestSegmentInstruction(semantic, 0x51000000,
                    0x51010000, 0, emitted, error),
            error.empty() ? "locked FS/GS CMPXCHG did not emit" : error.c_str());
        require(std::search(emitted.thunk.begin(), emitted.thunk.end(),
                    fixture.expected.begin(), fixture.expected.end()) != emitted.thunk.end(),
            "locked FS/GS CMPXCHG emitted an incorrect machine encoding");
        require(emitted.thunk.size() <= kGuestTlsThunkStride,
            "locked FS/GS CMPXCHG exceeded its thunk slot");
    }
}

void rejects_invalid_and_truncated_streams() {
    constexpr std::array<uint8_t, 2> truncated{0x48, 0x8b};
    bool failed = false;
    try {
        (void)winand::guest::DecodeGuestCode(truncated, 0x2000);
    } catch (const winand::guest::DecodeError&) {
        failed = true;
    }
    require(failed, "truncated instruction was accepted");

    constexpr std::array<uint8_t, 1> invalid{0x0f};
    failed = false;
    try {
        (void)winand::guest::DecodeGuestCode(invalid, 0x3000);
    } catch (const winand::guest::DecodeError&) {
        failed = true;
    }
    require(failed, "invalid instruction was accepted");
}

void rejects_invalid_or_truncated_tail_after_valid_code() {
    constexpr uint64_t base = 0x5000;
    constexpr std::array<uint8_t, 2> invalid_tail{0x90, 0x0f};
    bool failed_at_tail = false;
    try {
        (void)winand::guest::DecodeGuestCode(invalid_tail, base);
    } catch (const winand::guest::DecodeError& error) {
        failed_at_tail = std::string(error.what()).find("0x5001") != std::string::npos;
    }
    require(failed_at_tail, "invalid trailing byte was not rejected at its guest address");

    constexpr std::array<uint8_t, 3> truncated_tail{0x90, 0x48, 0x8b};
    failed_at_tail = false;
    bool reported_trailing_bytes = false;
    try {
        (void)winand::guest::DecodeGuestCode(truncated_tail, base);
    } catch (const winand::guest::DecodeError& error) {
        const std::string message(error.what());
        failed_at_tail = message.find("0x5001") != std::string::npos;
        reported_trailing_bytes = message.find("bytes=48 8b") != std::string::npos;
    }
    require(failed_at_tail, "truncated trailing instruction was not rejected at its guest address");
    require(reported_trailing_bytes,
            "truncated instruction error did not report the remaining bytes");
}

void reports_guest_address_when_stream_range_overflows() {
    constexpr std::array<uint8_t, 2> code{0x90, 0x90};
    bool identified_range_start = false;
    try {
        (void)winand::guest::DecodeGuestCode(code, UINT64_MAX);
    } catch (const winand::guest::DecodeError& error) {
        identified_range_start =
            std::string(error.what()).find("0xffffffffffffffff") != std::string::npos;
    }
    require(identified_range_start,
            "overflowing stream error did not identify its guest address");
}

void decodes_exactly_one_translation_site() {
    constexpr std::array<uint8_t, 1> ret{0xc3};
    const auto decoded = winand::guest::DecodeGuestInstruction(ret, 0x7000);
    require(decoded.guest_address == 0x7000 && decoded.length == ret.size(),
            "single-instruction decoder returned the wrong site");

    constexpr std::array<uint8_t, 2> two_instructions{0x90, 0xc3};
    bool rejected = false;
    try {
        (void)winand::guest::DecodeGuestInstruction(two_instructions, 0x7000);
    } catch (const winand::guest::DecodeError&) {
        rejected = true;
    }
    require(rejected, "multiple instructions were accepted as one translation site");
}

void validates_control_flow_targets_against_instruction_boundaries() {
    constexpr uint64_t base = 0x8000;
    constexpr std::array<uint8_t, 6> valid_call{
        0xe8, 0, 0, 0, 0, // call the ret at the next instruction boundary
        0xc3};
    const auto valid = winand::guest::DecodeGuestCode(valid_call, base);
    winand::guest::ValidateGuestControlFlowTargets(valid, base, valid_call.size());

    constexpr std::array<uint8_t, 6> target_inside_instruction{
        0xeb, 0x01,       // jmp to byte 3, inside the following instruction
        0x48, 0x89, 0xc0, // mov rax, rax
        0xc3};
    bool rejected = false;
    try {
        const auto decoded = winand::guest::DecodeGuestCode(
            target_inside_instruction, base);
        winand::guest::ValidateGuestControlFlowTargets(
            decoded, base, target_inside_instruction.size());
    } catch (const winand::guest::DecodeError&) {
        rejected = true;
    }
    require(rejected, "branch into the middle of an instruction was accepted");

    constexpr std::array<uint8_t, 5> target_outside_range{
        0xe9, 0x10, 0, 0, 0};
    rejected = false;
    try {
        const auto decoded = winand::guest::DecodeGuestCode(target_outside_range, base);
        winand::guest::ValidateGuestControlFlowTargets(
            decoded, base, target_outside_range.size());
    } catch (const winand::guest::DecodeError&) {
        rejected = true;
    }
    require(rejected, "cross-range direct branch without a dispatcher link was accepted");
}

void identifies_host_segment_base_instructions() {
    constexpr std::array<uint8_t, 23> code{
        0xf3, 0x48, 0x0f, 0xae, 0xc0, // rdfsbase rax
        0xf3, 0x48, 0x0f, 0xae, 0xc8, // rdgsbase rax
        0xf3, 0x48, 0x0f, 0xae, 0xd0, // wrfsbase rax
        0xf3, 0x48, 0x0f, 0xae, 0xd8, // wrgsbase rax
        0x0f, 0x01, 0xf8};             // swapgs
    const auto decoded = winand::guest::DecodeGuestCode(code, 0x4000);
    require(decoded.size() == 5, "segment-base instruction count mismatch");
    constexpr std::array operations{
        winand::guest::GuestSegmentBaseOperation::read_fs,
        winand::guest::GuestSegmentBaseOperation::read_gs,
        winand::guest::GuestSegmentBaseOperation::write_fs,
        winand::guest::GuestSegmentBaseOperation::write_gs,
        winand::guest::GuestSegmentBaseOperation::swap_gs};
    for (size_t index = 0; index < decoded.size(); ++index) {
        const auto& instruction = decoded[index];
        require(instruction.is_segment_base_instruction,
                "host segment-base instruction was not identified");
        require(instruction.segment_accesses.empty(),
                "segment-base instruction unexpectedly reported a memory operand");
        require(instruction.segment_base_operation == operations[index],
                "segment-base operation kind mismatch");
        if (index < 4) {
            require(instruction.segment_base_register == 0 &&
                    instruction.segment_base_width == 64,
                    "segment-base register or width mismatch");
        }
    }
}

void rejects_guest_fs_gs_selector_accesses() {
    constexpr std::array<std::array<uint8_t, 2>, 4> instructions{{
        {0x8c, 0xe0}, // mov ax, fs
        {0x8c, 0xe8}, // mov ax, gs
        {0x8e, 0xe0}, // mov fs, ax
        {0x8e, 0xe8}, // mov gs, ax
    }};
    for (const auto& bytes : instructions) {
        const auto decoded = winand::guest::DecodeGuestCode(bytes, 0x2400);
        require(decoded.size() == 1 &&
                decoded.front().is_host_segment_selector_access,
                "FS selector operation was not marked host-sensitive");
        winand::guest::GuestInstructionSemantics semantics{};
        std::string error;
        require(!winand::guest::ClassifyGuestInstruction(
                    decoded.front(), semantics, error) &&
                error.find("FS/GS selector") != std::string::npos,
                "unadapted guest FS selector operation was admitted");
    }
}

void shared_instruction_backend_emits_syscall_traps_and_preserves_plain_code() {
    constexpr std::array<uint8_t, 2> syscall{0x0f, 0x05};
    const auto decoded_syscall = winand::guest::DecodeGuestCode(syscall, 0x1000);
    require(decoded_syscall.size() == 1, "SYSCALL instruction count mismatch");
    winand::guest::GuestInstructionSemantics semantics{};
    std::string error;
    require(winand::guest::ClassifyGuestInstruction(
                decoded_syscall.front(), semantics, error) &&
            semantics.kind == winand::guest::GuestInstructionKind::syscall,
            "shared backend did not classify guest SYSCALL");
    winand::guest::GuestSegmentTranslation emitted{};
    require(winand::guest::EmitGuestInstruction(
                decoded_syscall.front(), semantics, 0x1000, 0, 0, emitted, error) &&
            emitted.replacement == std::vector<uint8_t>{0x0f, 0x0b} &&
            emitted.thunk.empty(),
            "shared backend did not emit the registered UD2 gateway site");

    constexpr std::array<uint8_t, 2> linux_int80{0xcd, 0x80};
    const auto decoded_int80 = winand::guest::DecodeGuestCode(linux_int80, 0x1800);
    require(decoded_int80.size() == 1 && decoded_int80.front().is_software_interrupt &&
            !winand::guest::ClassifyGuestInstruction(
                decoded_int80.front(), semantics, error) &&
            error.find("software interrupt") != std::string::npos,
            "shared backend admitted an unvirtualized Linux INT 0x80 syscall");

    constexpr std::array<uint8_t, 1> int3{0xcc};
    const auto decoded_int3 = winand::guest::DecodeGuestCode(int3, 0x1900);
    winand::guest::GuestSegmentTranslation emitted_int3{};
    require(decoded_int3.size() == 1 && decoded_int3.front().is_software_interrupt &&
            winand::guest::ClassifyGuestInstruction(
                decoded_int3.front(), semantics, error) &&
            semantics.kind == winand::guest::GuestInstructionKind::breakpoint &&
            winand::guest::EmitGuestInstruction(
                decoded_int3.front(), semantics, 0x1900, 0, 0, emitted_int3, error) &&
            emitted_int3.replacement == std::vector<uint8_t>{0xcc} &&
            emitted_int3.thunk.empty(),
            "shared backend did not preserve INT3 for the guest SIGTRAP adapter");

    constexpr std::array<uint8_t, 3> sysenter{0x0f, 0x34, 0xc3};
    const auto decoded_sysenter = winand::guest::DecodeGuestCode(sysenter, 0x1a00);
    require(decoded_sysenter.size() == 2 &&
            decoded_sysenter.front().is_guest_system_transition &&
            !winand::guest::ClassifyGuestInstruction(
                decoded_sysenter.front(), semantics, error) &&
            error.find("system-transition") != std::string::npos,
            "shared backend admitted an unvirtualized guest SYSENTER");

    constexpr std::array<std::array<uint8_t, 2>, 2> guest_returns{{
        {0x0f, 0x35}, // SYSEXIT
        {0x0f, 0x07}, // SYSRET
    }};
    for (size_t index = 0; index < guest_returns.size(); ++index) {
        const auto decoded = winand::guest::DecodeGuestCode(
            guest_returns[index], 0x1b00 + index * 2);
        require(decoded.size() == 1 && decoded.front().is_guest_system_transition &&
                !winand::guest::ClassifyGuestInstruction(decoded.front(), semantics, error),
                "shared backend admitted a guest privileged system return");
    }

    constexpr std::array<uint8_t, 3> prefixed_syscall{0xf3, 0x0f, 0x05};
    winand::guest::DecodedInstruction decoded_prefixed{};
    decoded_prefixed.is_syscall = true;
    decoded_prefixed.length = static_cast<uint8_t>(prefixed_syscall.size());
    std::copy(prefixed_syscall.begin(), prefixed_syscall.end(),
              decoded_prefixed.bytes.begin());
    require(!winand::guest::ClassifyGuestInstruction(
                decoded_prefixed, semantics, error),
            "shared backend admitted a prefixed guest SYSCALL");

    constexpr std::array<uint8_t, 1> nop{0x90};
    const auto decoded_nop = winand::guest::DecodeGuestCode(nop, 0x2000);
    require(decoded_nop.size() == 1 &&
            winand::guest::ClassifyGuestInstruction(
                decoded_nop.front(), semantics, error) &&
            semantics.kind == winand::guest::GuestInstructionKind::ordinary &&
            winand::guest::EmitGuestInstruction(
                decoded_nop.front(), semantics, 0x2000, 0, 0, emitted, error) &&
            emitted.replacement == std::vector<uint8_t>{0x90},
            "shared backend changed an ordinary guest instruction");

    auto invalid_length = decoded_nop.front();
    invalid_length.length = 0;
    require(!winand::guest::ClassifyGuestInstruction(
                invalid_length, semantics, error) &&
            error.find("invalid length") != std::string::npos,
            "shared classifier admitted an empty decoded instruction");
    invalid_length.length = static_cast<uint8_t>(
        winand::guest::DecodedInstruction::kMaximumLength + 1);
    require(!winand::guest::ClassifyGuestInstruction(
                invalid_length, semantics, error),
            "shared classifier admitted an oversized decoded instruction");

    auto mismatched_semantics = semantics;
    mismatched_semantics.kind = winand::guest::GuestInstructionKind::syscall;
    require(!winand::guest::EmitGuestInstruction(
                decoded_nop.front(), mismatched_semantics,
                0x2000, 0, 0, emitted, error) &&
            error.find("do not match shared classification") != std::string::npos,
            "shared emitter accepted semantics from a different instruction");
}

} // namespace

int main() try {
    decodes_instruction_boundaries_and_guest_sensitive_operations();
    preserves_ignored_segment_override_prefixes();
    identifies_indirect_calls_and_jumps_without_targets();
    decodes_indirect_memory_control_flow_targets();
    resolves_indirect_targets_with_guest_register_and_segment_state();
    decodes_rip_relative_memory_targets();
    decodes_segmented_register_indexed_mov_operands();
    translates_byte_and_sign_extending_guest_segment_moves();
    emits_based_indexed_fs_gs_immediate_and_register_operations();
    translates_byte_and_word_fs_gs_integer_operations();
    translates_locked_fs_gs_cmpxchg_for_all_integer_widths();
    rejects_invalid_and_truncated_streams();
    rejects_invalid_or_truncated_tail_after_valid_code();
    reports_guest_address_when_stream_range_overflows();
    decodes_exactly_one_translation_site();
    validates_control_flow_targets_against_instruction_boundaries();
    identifies_host_segment_base_instructions();
    rejects_guest_fs_gs_selector_accesses();
    shared_instruction_backend_emits_syscall_traps_and_preserves_plain_code();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
