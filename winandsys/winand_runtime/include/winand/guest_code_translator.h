#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#include "export.h"

namespace winand::guest {

using GuestFsSlotResolver = uint32_t (*)(uint32_t guest_offset);

struct DynamicShadowInstruction final {
    size_t site_offset = 0;
    size_t instruction_length = 0;
    int32_t displacement = 0;
    uint32_t immediate = 0;
    uint8_t operation = 0;
    uint8_t register_index = 0;
    uint8_t operand_width = 0;
    uint8_t base_register = 0xff;
    uint8_t index_register = 0xff;
    uint8_t scale = 1;
    bool uses_guest_fs_base = false;
    bool compute_effective_address = false;
};

struct DynamicTranslation final {
    std::vector<uint8_t> bytes;
    size_t translated_thread_accesses = 0;
    std::vector<size_t> syscall_sites;
    std::vector<DynamicShadowInstruction> shadow_instructions;
};

// Translate read-only FS memory operations whose absolute displacement lies
// within a mirrored Bionic TLS slot (0 through 88), selected based/indexed FS
// MOV operations through guest_fs_base, and the currently supported
// absolute GS test/compare, immediate/register store, qword/dword load, locked
// dword compare-exchange, and indirect-call forms. 32/64-bit GS MOV operations
// with 64-bit base/index/scale addressing use the guest GS base through WUGE
// shadow thunks.
// The four RDFSBASE/WRFSBASE/RDGSBASE/WRGSBASE instructions use the shared
// guest-state thunk emitter. SYSCALL is replaced with UD2 and recorded for
// the shared guest syscall gateway. Unsupported segment forms fail closed.
DynamicTranslation TranslatePublishedGuestCode(std::span<const uint8_t> code,
                                                GuestFsSlotResolver resolve_slot,
                                                uint64_t guest_base = 0,
                                                uint64_t shadow_base = 0);

// Publication callback used by libbionic-win's JIT hook. It reads the
// authoritative guest source and emits the same-sized host representation into
// a private shadow buffer. It never modifies guest source bytes.
int TranslatePublishedGuestCodeToShadow(void* guest_code, void* shadow_buffer,
                                       size_t length) noexcept;

// Execute a statically loaded ELF function through the same WUGE translator
// used for published dynamic guest code. The caller holds the owning image.
int BIONIC_CALL DispatchStaticGuestCallback(const void* guest_entry,
                                           size_t code_size,
                                           void* argument) noexcept;

} // namespace winand::guest
