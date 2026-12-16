#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>

namespace winand::elf {

// Bionic slot 11 holds the emulated ART thread base.
inline constexpr unsigned kLastGuestFsOffset = 11 * 8;

// WUGE TEB anchor: the byte offset of the inline Windows TLS slot for the
// GuestThreadState pointer is 0x1480 + index*8 on validated builds. The
// displacement is baked by the caller, who must have validated the fast path
// (linuxbionic probe) -- see BuildGuestFsAnchorPatch.
inline constexpr uint32_t kGuestThreadAnchorTebBase = 0x1480;
// offsetof(winand_guest_thread_state, guest_fs_base) -- pinned in
// winand/guest_thread_state.h by static_assert.
inline constexpr uint32_t kGuestFsBaseCtxOffset = 0;
// offsetof(winand_guest_thread_state, guest_gs_base) -- same pinning.
inline constexpr uint32_t kGuestGsBaseCtxOffset = 8;

struct GuestFsPatch {
    std::array<unsigned char, 9> instruction{};
    std::array<unsigned char, 32> thunk{};
    size_t thunk_size = 0;
};

// Only the canonical fixed-slot MOV loads handled by the existing VEH recovery
// are translated. The destination is the sole scratch register; no stack,
// flags, or Windows segment bases are changed.
inline GuestFsPatch BuildGuestFsPatch(std::span<const unsigned char> instruction,
                                     uint64_t address, uint64_t thunk_address,
                                     uint64_t layout) {
    if (instruction.size() != 9 || instruction[0] != 0x64 ||
        (instruction[1] != 0x48 && instruction[1] != 0x4c) ||
        instruction[2] != 0x8b || (instruction[3] & 0xc7) != 4 ||
        instruction[4] != 0x25 || instruction[6] || instruction[7] || instruction[8] ||
        instruction[5] > kLastGuestFsOffset || instruction[5] % 8)
        throw std::runtime_error("Unsupported guest FS fixed-slot load");
    const unsigned reg = ((instruction[3] >> 3) & 7) | ((instruction[1] & 4) << 1);
    if (reg == 4) throw std::runtime_error("Guest FS load cannot use RSP as scratch");
    const auto index = static_cast<uint32_t>(layout >> 32);
    const auto slot = static_cast<uint32_t>(layout);
    if (index > INT32_MAX / 8 || slot > INT32_MAX - kLastGuestFsOffset)
        throw std::runtime_error("Windows static TLS layout is outside FS thunk range");
    if (address > UINT64_MAX - 9 || thunk_address > UINT64_MAX - 32)
        throw std::runtime_error("Invalid guest FS thunk address");

    GuestFsPatch patch;
    const auto put32 = [](unsigned char* out, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) out[i] = static_cast<unsigned char>(value >> (8 * i));
    };
    const auto jump = [&](unsigned char* out, uint64_t from, uint64_t to) {
        const auto next = from + 5;
        if ((to >= next && to - next > INT32_MAX) ||
            (to < next && next - to > uint64_t{INT32_MAX} + 1))
            throw std::runtime_error("Guest FS thunk is outside rel32 range");
        out[0] = 0xe9;
        put32(out + 1, static_cast<uint32_t>(to - next));
    };
    const unsigned low = reg & 7, high = reg >> 3;
    auto* cursor = patch.thunk.data();
    // GS:[0x58] -> Windows static TLS vector -> bionic module TLS block.
    *cursor++ = 0x65;
    *cursor++ = static_cast<unsigned char>(0x48 | (high << 2));
    *cursor++ = 0x8b;
    *cursor++ = static_cast<unsigned char>((low << 3) | 4);
    *cursor++ = 0x25;
    put32(cursor, 0x58);
    cursor += 4;
    const auto load = [&](uint32_t displacement) {
        *cursor++ = static_cast<unsigned char>(0x48 | (high << 2) | high);
        *cursor++ = 0x8b;
        *cursor++ = static_cast<unsigned char>(0x80 | (low << 3) | low);
        if (low == 4) *cursor++ = 0x24; // R12 requires SIB.
        put32(cursor, displacement);
        cursor += 4;
    };
    load(index * 8);
    // guest_slots is an inline array, not a pointer-valued TLS variable.
    load(slot + instruction[5]);
    const auto length = static_cast<size_t>(cursor - patch.thunk.data());
    jump(cursor, thunk_address + length, address + instruction.size());
    patch.thunk_size = length + 5;
    patch.instruction.fill(0x90);
    jump(patch.instruction.data(), address, thunk_address);
    return patch;
}

// WUGE anchor variant of the FS fixed-slot load translation. Resolves the
// guest FS base through the TEB-anchored GuestThreadState instead of the
// Windows static-TLS vector:
//
//   mov dest, gs:[anchor_disp]          ; GuestThreadState*
//   mov dest, [dest + fs_base_ctx_off]  ; guest_fs_base (== Bionic TCB addr)
//   mov dest, [dest + bionic_offset]    ; skipped when bionic_offset == 0,
//                                       ; because fs:0 IS the guest FS base
//                                       ; (Bionic TLS_SLOT_SELF invariant)
//
// Same contract as BuildGuestFsPatch: the destination register is the only
// scratch, no stack/flags/hardware-segment changes. `anchor_disp` is
// kGuestThreadAnchorTebBase + anchor_index*8, baked by a caller that has
// validated the direct TEB read (libbionic probe); when validation fails the
// caller must use BuildGuestFsPatch instead.
inline GuestFsPatch BuildGuestFsAnchorPatch(std::span<const unsigned char> instruction,
                                            uint64_t address, uint64_t thunk_address,
                                            uint32_t anchor_disp, uint32_t fs_base_ctx_off) {
    if (instruction.size() != 9 || instruction[0] != 0x64 ||
        (instruction[1] != 0x48 && instruction[1] != 0x4c) ||
        instruction[2] != 0x8b || (instruction[3] & 0xc7) != 4 ||
        instruction[4] != 0x25 || instruction[6] || instruction[7] || instruction[8] ||
        instruction[5] > kLastGuestFsOffset || instruction[5] % 8)
        throw std::runtime_error("Unsupported guest FS fixed-slot load");
    const unsigned reg = ((instruction[3] >> 3) & 7) | ((instruction[1] & 4) << 1);
    if (reg == 4) throw std::runtime_error("Guest FS load cannot use RSP as scratch");
    // The absolute SIB disp32 is sign-extended in 64-bit mode. Anchor slots
    // are positive offsets from the TEB base, so reject values that would
    // encode a negative displacement instead of a valid slot.
    if (anchor_disp > INT32_MAX)
        throw std::runtime_error("Guest FS anchor displacement is outside positive TEB range");
    if (fs_base_ctx_off > INT32_MAX - kLastGuestFsOffset)
        throw std::runtime_error("Guest FS base context offset is outside thunk range");
    if (address > UINT64_MAX - 9 || thunk_address > UINT64_MAX - 32)
        throw std::runtime_error("Invalid guest FS thunk address");

    GuestFsPatch patch;
    const auto put32 = [](unsigned char* out, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) out[i] = static_cast<unsigned char>(value >> (8 * i));
    };
    const auto jump = [&](unsigned char* out, uint64_t from, uint64_t to) {
        const auto next = from + 5;
        if ((to >= next && to - next > INT32_MAX) ||
            (to < next && next - to > uint64_t{INT32_MAX} + 1))
            throw std::runtime_error("Guest FS thunk is outside rel32 range");
        out[0] = 0xe9;
        put32(out + 1, static_cast<uint32_t>(to - next));
    };
    const unsigned low = reg & 7, high = reg >> 3;
    auto* cursor = patch.thunk.data();
    const auto load = [&](uint32_t displacement) {
        *cursor++ = static_cast<unsigned char>(0x48 | (high << 2) | high);
        *cursor++ = 0x8b;
        *cursor++ = static_cast<unsigned char>(0x80 | (low << 3) | low);
        if (low == 4) *cursor++ = 0x24; // R12 requires SIB.
        put32(cursor, displacement);
        cursor += 4;
    };
    // mov reg, gs:[anchor_disp]  -- 64-bit absolute via GS (Windows TEB slot).
    *cursor++ = 0x65;
    *cursor++ = static_cast<unsigned char>(0x48 | (high << 2));
    *cursor++ = 0x8b;
    *cursor++ = static_cast<unsigned char>((low << 3) | 4);
    *cursor++ = 0x25;
    put32(cursor, anchor_disp);
    cursor += 4;
    // GuestThreadState* -> guest_fs_base.
    load(fs_base_ctx_off);
    // -> Bionic slot value, unless the load is fs:0 (the base itself).
    if (instruction[5] != 0) load(instruction[5]);
    const auto length = static_cast<size_t>(cursor - patch.thunk.data());
    if (length + 5 > patch.thunk.size())
        throw std::runtime_error("Guest FS anchor thunk exceeds slot");
    jump(cursor, thunk_address + length, address + instruction.size());
    patch.thunk_size = length + 5;
    patch.instruction.fill(0x90);
    jump(patch.instruction.data(), address, thunk_address);
    return patch;
}

} // namespace winand::elf
