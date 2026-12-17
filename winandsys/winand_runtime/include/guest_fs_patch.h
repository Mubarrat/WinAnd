#pragma once

#include "winand/guest_segment_base_thunk.h"
#include "winand/guest_instruction_translation.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>

namespace winand::elf {

// Bionic slot 11 holds the emulated ART thread base.
inline constexpr unsigned kLastGuestFsOffset = 11 * 8;
inline constexpr uint32_t kGuestFsBaseCtxOffset = 0;
inline constexpr uint32_t kGuestGsBaseCtxOffset = 8;

struct GuestFsPatch {
    std::array<unsigned char, 9> instruction{};
    std::array<unsigned char, winand::guest::kGuestTlsThunkStride> thunk{};
    size_t thunk_size = 0;
    size_t helper_fixup = 0;
};

// Translate a fixed-slot FS load using the documented Windows TLS API-backed
// state lookup. A zero helper address leaves an eight-byte process-binding
// fixup for a prepared TLS plan; static ELF loading supplies the runtime
// helper address directly.
inline GuestFsPatch BuildGuestFsLookupPatch(
        std::span<const unsigned char> instruction, uint64_t address,
        uint64_t thunk_address, uintptr_t helper_address,
        uint32_t fs_base_ctx_off) {
    if (instruction.size() != 9 || fs_base_ctx_off != kGuestFsBaseCtxOffset)
        throw std::runtime_error("Unsupported guest FS fixed-slot load");

    const auto bytes = std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(instruction.data()), instruction.size());
    const auto decoded = winand::guest::DecodeGuestInstruction(bytes, address);
    if (decoded.length != instruction.size() || decoded.segment_accesses.size() != 1)
        throw std::runtime_error("Guest FS fixed-slot input is not one decoded instruction");
    const auto& access = decoded.segment_accesses.front();
    if (access.segment != winand::guest::SegmentRegister::fs ||
        !access.absolute_address || access.displacement_size != sizeof(int32_t) ||
        access.displacement < 0 || access.displacement > kLastGuestFsOffset ||
        access.displacement % 8 || access.size_bits != 64 || !access.reads ||
        access.writes || !access.plain_move || access.data_register_size_bits != 64)
        throw std::runtime_error("Unsupported guest FS fixed-slot load");

    winand::guest::GuestInstructionSemantics semantics{};
    std::string error;
    if (!winand::guest::ClassifyGuestInstruction(decoded, semantics, error) ||
        semantics.kind != winand::guest::GuestInstructionKind::segment)
        throw std::runtime_error(error.empty()
            ? "Unsupported guest FS fixed-slot semantics" : error);

    winand::guest::GuestSegmentTranslation translated;
    if (!winand::guest::EmitGuestInstruction(decoded, semantics,
            static_cast<uintptr_t>(address), static_cast<uintptr_t>(thunk_address),
            helper_address, translated, error) ||
        translated.replacement.size() != instruction.size() ||
        translated.thunk.size() > winand::guest::kGuestTlsThunkStride)
        throw std::runtime_error(error.empty()
            ? "Shared guest FS translation exceeds its fixed-slot record" : error);

    GuestFsPatch patch{};
    std::copy(translated.replacement.begin(), translated.replacement.end(),
              patch.instruction.begin());
    std::copy(translated.thunk.begin(), translated.thunk.end(), patch.thunk.begin());
    patch.thunk_size = translated.thunk.size();
    patch.helper_fixup = translated.helper_fixup;
    return patch;
}

} // namespace winand::elf
