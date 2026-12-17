#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#include "export.h"
#include "winand/guest_instruction_translation.h"

namespace winand::guest {

using GuestFsSlotResolver = uint32_t (*)(uint32_t guest_offset);

using DynamicShadowInstruction = GuestShadowInstruction;

struct GuestPcMapEntry final {
    size_t shadow_offset = 0;
    size_t shadow_length = 0;
    size_t guest_offset = 0;
    size_t guest_length = 0;
    bool linear = false;
};

struct DynamicTranslation final {
    // Relocated source with finalized syscall gateway sites. Segment-site
    // bytes remain source bytes until publication supplies a thunk address;
    // shadow_instructions carries those pending operations.
    std::vector<uint8_t> bytes;
    size_t translated_thread_accesses = 0;
    std::vector<size_t> syscall_sites;
    // Source offsets that begin decoded instructions. Only these offsets may
    // be used as externally supplied guest entrypoints after publication.
    std::vector<size_t> instruction_entries;
    std::vector<DynamicShadowInstruction> shadow_instructions;
    std::vector<GuestPcMapEntry> pc_map;
};

// Translate supported FS/GS memory operations through GuestThreadState:
// absolute and based/indexed register MOV, absolute TEST, immediate store and
// compare, and absolute locked dword compare-exchange. Indirect calls and jumps
// are rejected until a generation-aware target dispatcher is available.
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

// Execute a statically loaded ELF function through the same WUGE translator
// used for published dynamic guest code. The caller holds the owning image.
int BIONIC_CALL DispatchStaticGuestCallback(const void* guest_entry,
                                           size_t code_size,
                                           void* argument) noexcept;

} // namespace winand::guest
