#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace winand::guest {

using GuestFsSlotResolver = uint32_t (*)(uint32_t guest_offset);

struct DynamicTranslation final {
    std::vector<uint8_t> bytes;
    size_t translated_thread_accesses = 0;
    std::vector<size_t> syscall_sites;
};

// Translate read-only FS memory operations whose absolute displacement lies
// within a mirrored Bionic TLS slot (0 through 88). The operation must access
// at most one pointer-sized slot and retain a fixed disp32 encoding. The FS
// prefix and displacement are rewritten to the equivalent Windows GS:TEB TLS
// address without changing instruction length. SYSCALL is replaced with UD2
// and recorded for the shared guest syscall gateway. Guest GS memory accesses,
// other FS forms, stores, and segment-base instructions fail closed. Correct
// GS translation requires relocated code plus branch fixups, guest-PC/ART
// metadata updates, and dispatch through the translated entry; rewriting the
// segment prefix in place would access the Windows TEB and corrupt semantics.
DynamicTranslation TranslatePublishedGuestCode(std::span<const uint8_t> code,
                                                GuestFsSlotResolver resolve_slot);

// Publication callback used by libbionic-win's JIT hook. It validates both
// aliases, translates the complete snapshot, and only then copies through the
// writable view. Returns zero on success and nonzero without partial writes.
int TranslatePublishedGuestCodeInPlace(void* executable_code, void* writable_alias,
                                       size_t length) noexcept;

} // namespace winand::guest
