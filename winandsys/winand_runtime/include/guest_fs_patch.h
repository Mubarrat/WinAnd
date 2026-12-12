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

} // namespace winand::elf
