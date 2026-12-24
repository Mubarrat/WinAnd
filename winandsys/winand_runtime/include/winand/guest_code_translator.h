#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>
#include "libc/guest_code_identity.h"
#include "export.h"
#include "winand/guest_instruction_translation.h"

namespace winand::guest {

using GuestFsSlotResolver = uint32_t (*)(uint32_t guest_offset);

using DynamicShadowInstruction = GuestShadowInstruction;

struct DynamicControlFlowSite final {
    size_t instruction_offset = 0;
    size_t shadow_offset = 0;
    uint8_t instruction_length = 0;
    GuestControlFlowKind kind = GuestControlFlowKind::call;
};

struct GuestPcMapEntry final {
    size_t shadow_offset = 0;
    size_t shadow_length = 0;
    size_t guest_offset = 0;
    size_t guest_length = 0;
    bool linear = false;
    bool continuation = false;
};

struct DynamicTranslation final {
    // Relocated source with finalized syscall gateway sites. Segment-site
    // bytes remain source bytes until publication supplies a thunk address;
    // shadow_instructions carries those pending operations.
    std::vector<uint8_t> bytes;
    size_t translated_thread_accesses = 0;
    std::vector<size_t> syscall_sites;
    // CALL/RET traps are registered against these source and shadow offsets
    // before a translated generation becomes executable.
    std::vector<DynamicControlFlowSite> control_flow_sites;
    // Source offsets that begin decoded instructions. Only these offsets may
    // be used as externally supplied guest entrypoints after publication.
    std::vector<size_t> instruction_entries;
    std::vector<DynamicShadowInstruction> shadow_instructions;
    std::vector<GuestPcMapEntry> pc_map;
};

// Translate supported FS/GS memory operations through GuestThreadState:
// based/indexed register MOV (byte/word/dword/qword), MOVZX/MOVSX/MOVSXD,
// based/indexed TEST and CMP immediate/register forms, immediate MOV stores,
// and locked dword compare-exchange. CALL/RET instructions
// use generation-aware dispatch traps. Supported indirect JMP instructions
// resolve a verified target and either remain in the active shadow generation
// or transfer the active lease to a published target generation. Unsupported
// control-flow forms fail closed.
// The four RDFSBASE/WRFSBASE/RDGSBASE/WRGSBASE instructions use the shared
// guest-state thunk emitter. SYSCALL is replaced with UD2 and recorded for
// the shared guest syscall gateway. Unsupported segment forms fail closed.
// `resolve_slot` remains in the signature for API compatibility and is ignored:
// guest FS accesses are never redirected to Windows TEB TLS slots.
DynamicTranslation TranslatePublishedGuestCode(std::span<const uint8_t> code,
                                                GuestFsSlotResolver resolve_slot,
                                                uint64_t guest_base = 0,
                                                uint64_t shadow_base = 0);

// Publication callback used by libbionic-win's JIT hook. It reads the
// authoritative guest source and emits a capacity-bounded host representation
// into a private shadow buffer. Translation may expand instructions and records
// the resulting guest-to-shadow PC map. It never modifies guest source bytes.
int TranslatePublishedGuestCodeToShadow(void* guest_code, void* shadow_buffer,
    size_t shadow_capacity, size_t source_length,
    size_t* translated_length) noexcept;

// Resolve an indirect guest CALL/JMP operand from an explicit guest context,
// then acquire and enter the target's current published generation. A
// successful call scope releases its lease when the scope leaves on the same
// thread. The scope is not movable and must not outlive the current thread.
class GuestIndirectCallScope final {
public:
    GuestIndirectCallScope() = default;
    ~GuestIndirectCallScope();
    GuestIndirectCallScope(const GuestIndirectCallScope&) = delete;
    GuestIndirectCallScope& operator=(const GuestIndirectCallScope&) = delete;
    GuestIndirectCallScope(GuestIndirectCallScope&&) = delete;
    GuestIndirectCallScope& operator=(GuestIndirectCallScope&&) = delete;

    void* entry() const noexcept { return entry_; }
    explicit operator bool() const noexcept { return entry_ != nullptr; }

private:
    friend bool BeginGuestIndirectCall(
        const DecodedInstruction&, const GuestRegisterContext&,
        uint64_t, uint64_t, GuestIndirectTargetReader, void*,
        GuestIndirectCallScope&, std::string&);
    void* entry_ = nullptr;
    uint32_t owner_thread_ = 0;
};

bool BeginGuestIndirectCall(
    const DecodedInstruction& instruction,
    const GuestRegisterContext& registers,
    uint64_t guest_fs_base, uint64_t guest_gs_base,
    GuestIndirectTargetReader read_target, void* reader_context,
    GuestIndirectCallScope& scope, std::string& error);

// VEH callback for publication-registered CALL/RET trap sites. It decodes the
// authoritative source instruction, resolves guest TLS/memory operands, and
// updates the Windows x64 CONTEXT only after acquiring the target generation.
int DispatchGuestControlFlow(uintptr_t guest_pc,
    const uint8_t* original_instruction, size_t instruction_length,
    uint8_t control_flow_kind, void* host_context) noexcept;

// Execute a statically loaded ELF function through the same WUGE translator
// used for published dynamic guest code. The caller holds the owning image.
int BIONIC_CALL PrepareStaticGuestFunction(const void* guest_entry,
                                           size_t code_size) noexcept;
int BIONIC_CALL DispatchStaticGuestCallback(const void* guest_entry,
                                           size_t code_size,
                                           void* argument) noexcept;

} // namespace winand::guest
