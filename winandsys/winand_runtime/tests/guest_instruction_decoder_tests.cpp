#include "winand/guest_instruction_decoder.h"

#include <array>
#include <cstdlib>
#include <iostream>
#include <string>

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

void identifies_host_segment_base_instructions() {
    constexpr std::array<uint8_t, 23> code{
        0xf3, 0x48, 0x0f, 0xae, 0xc0, // rdfsbase rax
        0xf3, 0x48, 0x0f, 0xae, 0xc8, // rdgsbase rax
        0xf3, 0x48, 0x0f, 0xae, 0xd0, // wrfsbase rax
        0xf3, 0x48, 0x0f, 0xae, 0xd8, // wrgsbase rax
        0x0f, 0x01, 0xf8};             // swapgs
    const auto decoded = winand::guest::DecodeGuestCode(code, 0x4000);
    require(decoded.size() == 5, "segment-base instruction count mismatch");
    for (const auto& instruction : decoded) {
        require(instruction.is_segment_base_instruction,
                "host segment-base instruction was not identified");
        require(instruction.segment_accesses.empty(),
                "segment-base instruction unexpectedly reported a memory operand");
    }
}

} // namespace

int main() {
    decodes_instruction_boundaries_and_guest_sensitive_operations();
    decodes_rip_relative_memory_targets();
    rejects_invalid_and_truncated_streams();
    rejects_invalid_or_truncated_tail_after_valid_code();
    reports_guest_address_when_stream_range_overflows();
    decodes_exactly_one_translation_site();
    identifies_host_segment_base_instructions();
    return 0;
}
