#pragma once

#include "winand/guest_instruction_decoder.h"
#include "winand/guest_memory.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

namespace winand::guest {

enum class GuestShadowOperation : uint8_t {
    none = 0,
    test_imm32 = 1,
    load_qword = 2,
    store_qword = 3,
    compare_imm8 = 4,
    load_dword = 6,
    store_dword = 7,
    store_imm32 = 8,
    lock_cmpxchg_dword = 9,
    store_imm64 = 10,
    read_guest_fs_base = 11,
    write_guest_fs_base = 12,
    read_guest_gs_base = 13,
    write_guest_gs_base = 14,
    load_zero_extend_word = 15,
    store_word = 16,
    compare_register = 17,
    push_qword = 18,
    gs_addr32_load_qword = 19,
    load_zero_extend_byte = 20,
    load_sign_extend_byte = 21,
    load_sign_extend_word = 22,
    load_sign_extend_dword = 23,
    store_byte = 24,
    load_byte = 25,
    load_word = 26,
    compare_imm32 = 27,
    test_register = 28,
    add_imm8 = 29,
    add_imm32 = 30,
    or_imm8 = 31,
    or_imm32 = 32,
    and_imm8 = 33,
    and_imm32 = 34,
    sub_imm8 = 35,
    sub_imm32 = 36,
    xor_imm8 = 37,
    xor_imm32 = 38,
    add_register = 39,
    or_register = 40,
    and_register = 41,
    sub_register = 42,
    xor_register = 43,
    increment_memory = 44,
    decrement_memory = 45,
    bitwise_not_memory = 46,
    negate_memory = 47,
    shift_immediate = 48,
    shift_one = 49,
    shift_cl = 50,
    test_imm8 = 51,
    lock_cmpxchg_memory = 52,
    compare_register_memory = 53,
};

enum class GuestInstructionKind : uint8_t {
    ordinary,
    syscall,
    breakpoint,
    segment,
    control_flow,
};

enum class GuestControlFlowKind : uint8_t {
    call = 1,
    indirect_jump = 2,
    return_from_call = 3,
    direct_jump = 4,
    conditional_branch = 5,
    loop_branch = 6,
};

// Producer-independent semantic description for one translated segment
// instruction. Preparation and runtime publication consume the same result.
struct GuestShadowInstruction final {
    // Guest source offset and translated shadow offset can differ after code
    // expansion. `site_offset` remains the source offset.
    size_t site_offset = 0;
    size_t shadow_offset = 0;
    uint64_t guest_address = 0;
    uint8_t instruction_length = 0;
    uint8_t replacement_length = 0;
    int32_t displacement = 0;
    uint32_t immediate = 0;
    uint8_t operation = static_cast<uint8_t>(GuestShadowOperation::none);
    uint8_t register_index = 0;
    uint8_t operand_width = 0;
    uint8_t access_width = 0;
    uint8_t base_register = 0xff;
    uint8_t index_register = 0xff;
    uint8_t scale = 1;
    uint8_t address_width_bits = 64;
    bool uses_guest_fs_base = false;
    bool compute_effective_address = false;

    friend bool operator==(const GuestShadowInstruction&,
                           const GuestShadowInstruction&) = default;
};

struct GuestSegmentTranslation final {
    std::vector<uint8_t> replacement;
    std::vector<uint8_t> thunk;
    size_t helper_fixup = 0;
};

struct GuestInstructionSemantics final {
    GuestInstructionKind kind = GuestInstructionKind::ordinary;
    GuestShadowInstruction segment{};
    GuestControlFlowKind control_flow = GuestControlFlowKind::call;

    friend bool operator==(const GuestInstructionSemantics&,
                           const GuestInstructionSemantics&) = default;
};

enum class GuestGpr : uint8_t {
    rax = 0,
    rcx = 1,
    rdx = 2,
    rbx = 3,
    rsp = 4,
    rbp = 5,
    rsi = 6,
    rdi = 7,
    r8 = 8,
    r9 = 9,
    r10 = 10,
    r11 = 11,
    r12 = 12,
    r13 = 13,
    r14 = 14,
    r15 = 15,
};

struct GuestRegisterContext final {
    static constexpr size_t kGeneralRegisterCount = 16;

    // x86-64 register encoding order. RSP is the guest value at the original
    // branch, before CALL applies its stack effect.
    std::array<uint64_t, kGeneralRegisterCount> general{};

    [[nodiscard]] constexpr uint64_t& operator[](GuestGpr index) noexcept {
        return general[static_cast<size_t>(index)];
    }

    [[nodiscard]] constexpr uint64_t operator[](GuestGpr index) const noexcept {
        return general[static_cast<size_t>(index)];
    }
};

static_assert(static_cast<uint8_t>(GuestGpr::r15) + 1 ==
              GuestRegisterContext::kGeneralRegisterCount);
static_assert(std::is_standard_layout_v<GuestRegisterContext>);
static_assert(std::is_trivially_copyable_v<GuestRegisterContext>);

// Boundary-local integer/control-flow snapshot, not persistent per-thread
// storage or a full x86-64 save area (SIMD/FPU state is outside this type).
// Segment bases/generations and the persistent logical R15 checkpoint remain
// owned by winand_guest_thread_state. A snapshot consumer must synchronize
// its R15 value explicitly at the entry/exit boundary.
struct GuestExecutionContext final {
    GuestRegisterContext registers{};
    GuestAddress rip = 0;
    uint64_t rflags = 0x2;
};

static_assert(std::is_standard_layout_v<GuestExecutionContext>);
static_assert(std::is_trivially_copyable_v<GuestExecutionContext>);
static_assert(GuestExecutionContext{}.rflags == 0x2);

using GuestIndirectTargetReader = bool (*)(GuestAddress guest_address,
                                           uint64_t& target,
                                           void* context);

// Resolve the guest target value of one decoded indirect CALL/JMP. Effective
// addresses use the supplied guest registers, FS/GS bases, and guest PC; the
// reader supplies guest memory semantics. This function does not grant an
// execution lease or make the target executable.
bool ResolveGuestIndirectBranchTarget(
    const DecodedInstruction& instruction,
    const GuestRegisterContext& registers,
    uint64_t guest_fs_base, uint64_t guest_gs_base,
    GuestIndirectTargetReader read_target, void* reader_context,
    uint64_t& target, std::string& error);

// Preferred overload: memory access is an explicit non-owning guest-memory
// view rather than an arbitrary callback/context pair. The compatibility
// overload above remains available to existing runtime adapters.
inline bool ResolveGuestIndirectBranchTarget(
        const DecodedInstruction& instruction,
        const GuestRegisterContext& registers,
        uint64_t guest_fs_base, uint64_t guest_gs_base,
        const GuestMemoryAccess& memory,
        uint64_t& target, std::string& error) {
    auto memory_context = memory;
    return ResolveGuestIndirectBranchTarget(
        instruction, registers, guest_fs_base, guest_gs_base,
        &GuestMemoryAccess::ReadTargetThunk, &memory_context, target, error);
}

// Context-aware overload. The saved guest RIP must identify the same source
// instruction as the decoded record; a mismatch is rejected rather than
// combining registers from one guest boundary with another instruction.
inline bool ResolveGuestIndirectBranchTarget(
        const DecodedInstruction& instruction,
        const GuestExecutionContext& execution,
        uint64_t guest_fs_base, uint64_t guest_gs_base,
        const GuestMemoryAccess& memory,
        uint64_t& target, std::string& error) {
    if (execution.rip != instruction.guest_address) {
        target = 0;
        error = "guest execution RIP does not match the decoded instruction address";
        return false;
    }
    return ResolveGuestIndirectBranchTarget(
        instruction, execution.registers, guest_fs_base, guest_gs_base,
        memory, target, error);
}

// Classifies one decoded FS/GS instruction for the shared guest-state
// translator. Returns false with a diagnostic when its exact semantics are
// unsupported; callers must reject the containing code range.
bool TranslateGuestSegmentInstruction(const DecodedInstruction& instruction,
                                      GuestShadowInstruction& result,
                                      std::string& error);

// Producer-independent classification for every instruction with guest
// execution semantics that differ from the Windows host. A Linux SYSCALL is
// admitted only in its exact two-byte encoding; FS/GS operations use the
// shared segment classifier above.
bool ClassifyGuestInstruction(const DecodedInstruction& instruction,
                              GuestInstructionSemantics& result,
                              std::string& error);

// Emits the length-preserving site replacement and shared guest-state thunk
// for one classifier-approved FS/GS instruction. A zero helper address leaves
// the documented TLS API lookup fixup at helper_fixup for prepared artifacts.
bool EmitGuestSegmentInstruction(const GuestShadowInstruction& instruction,
                                 uintptr_t site_address, uintptr_t thunk_address,
                                 uintptr_t helper_address,
                                 GuestSegmentTranslation& result,
                                 std::string& error);

// Emits an instruction's host representation. Ordinary instructions and the
// one-byte INT3 instruction retain their bytes, Linux SYSCALL becomes the
// registered UD2 gateway trap, and segment operations use the common thunk.
bool EmitGuestInstruction(const DecodedInstruction& decoded,
                          const GuestInstructionSemantics& semantics,
                          uintptr_t site_address, uintptr_t thunk_address,
                          uintptr_t helper_address,
                          GuestSegmentTranslation& result,
                          std::string& error);

// Replaces guest CALL/RET instructions with a registered shadow UD2 dispatch
// site. RET may expand from one byte to two; callers must record the resulting
// guest-to-shadow mapping before publication.
bool EmitGuestControlFlowInstruction(const DecodedInstruction& decoded,
                                     GuestControlFlowKind kind,
                                     GuestSegmentTranslation& result,
                                     std::string& error);

} // namespace winand::guest
