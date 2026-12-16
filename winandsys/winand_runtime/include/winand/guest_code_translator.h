#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace winand::guest {

using GuestFsSlotResolver = uint32_t (*)(uint32_t guest_offset);

struct DynamicShadowInstruction final {
    size_t site_offset = 0;
    size_t instruction_length = 0;
    int32_t displacement = 0;
    uint32_t immediate = 0;
    uint8_t operation = 0;
    uint8_t register_index = 0;
};

struct DynamicTranslation final {
    std::vector<uint8_t> bytes;
    size_t translated_thread_accesses = 0;
    std::vector<size_t> syscall_sites;
    std::vector<DynamicShadowInstruction> shadow_instructions;
};

// Translate read-only FS memory operations whose absolute displacement lies
// within a mirrored Bionic TLS slot (0 through 88), and the currently supported
// absolute GS test/compare, immediate/register store, qword/dword load, locked
// dword compare-exchange, and indirect-call forms through WUGE shadow thunks.
// SYSCALL is replaced with UD2 and recorded for the shared guest syscall
// gateway. Unsupported segment forms fail closed.
DynamicTranslation TranslatePublishedGuestCode(std::span<const uint8_t> code,
                                                GuestFsSlotResolver resolve_slot,
                                                uint64_t guest_base = 0,
                                                uint64_t shadow_base = 0);

// Publication callback used by libbionic-win's JIT hook. It reads the
// authoritative guest source and emits the same-sized host representation into
// a private shadow buffer. It never modifies guest source bytes.
int TranslatePublishedGuestCodeToShadow(void* guest_code, void* shadow_buffer,
                                       size_t length) noexcept;

} // namespace winand::guest
