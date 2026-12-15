#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace winand::guest {

using GuestFsSlotResolver = uint32_t (*)(uint32_t guest_offset);

struct DynamicTranslation final {
    std::vector<uint8_t> bytes;
    size_t translated_thread_loads = 0;
};

// Translate the narrowly supported dynamic-code subset in place-compatible
// form. Supported segment accesses are 9-byte 64-bit MOV loads from aligned
// Bionic FS slots 0 through 88. They become equivalent GS:TEB-inline-TLS
// loads with the same instruction length. Other FS/GS forms, stores, and
// SYSCALL instructions fail closed.
DynamicTranslation TranslatePublishedGuestCode(std::span<const uint8_t> code,
                                                GuestFsSlotResolver resolve_slot);

// Publication callback used by libbionic-win's JIT hook. It validates both
// aliases, translates the complete snapshot, and only then copies through the
// writable view. Returns zero on success and nonzero without partial writes.
int TranslatePublishedGuestCodeInPlace(void* executable_code, void* writable_alias,
                                       size_t length) noexcept;

} // namespace winand::guest
