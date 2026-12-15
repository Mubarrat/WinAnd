#include "winand/guest_code_translator.h"

#include "winand/guest_instruction_decoder.h"
#include "libc/tls.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace winand::guest {
namespace {

uint32_t ResolveBionicFsSlot(uint32_t guest_offset) {
    return winand_guest_fs_slot_teb_displacement(guest_offset);
}

} // namespace

DynamicTranslation TranslatePublishedGuestCode(std::span<const uint8_t> code,
                                                GuestFsSlotResolver resolve_slot) {
    if (!resolve_slot)
        throw std::runtime_error("guest FS slot resolver is unavailable");
    if (code.empty()) throw std::runtime_error("cannot translate an empty code range");

    const auto decoded = DecodeGuestCode(code, 0);
    DynamicTranslation result;
    result.bytes.assign(code.begin(), code.end());

    for (const auto& instruction : decoded) {
        if (instruction.is_syscall || instruction.is_segment_base_instruction)
            throw std::runtime_error(
                "dynamic guest syscall or segment-base instruction is unsupported");
        if (instruction.segment_accesses.empty()) continue;
        if (instruction.segment_accesses.size() != 1 ||
            !instruction.segment_accesses.front().reads ||
            instruction.segment_accesses.front().writes || instruction.length != 9)
            throw std::runtime_error("unsupported dynamic guest FS/GS access");

        const auto& bytes = instruction.bytes;
        const bool expected_form = (bytes[1] == 0x48 || bytes[1] == 0x4c) &&
            bytes[2] == 0x8b && (bytes[3] & 0xc7) == 0x04 && bytes[4] == 0x25;
        if (!expected_form || bytes[0] != 0x64)
            throw std::runtime_error("unsupported dynamic guest FS load encoding");

        const size_t offset = static_cast<size_t>(instruction.guest_address);
        const uint32_t guest_offset = static_cast<uint32_t>(bytes[5]) |
            (static_cast<uint32_t>(bytes[6]) << 8) |
            (static_cast<uint32_t>(bytes[7]) << 16) |
            (static_cast<uint32_t>(bytes[8]) << 24);
        if (guest_offset > 88 || guest_offset % 8)
            throw std::runtime_error("unsupported dynamic guest FS slot");
        const uint32_t teb_tls_displacement = resolve_slot(guest_offset);
        if (!teb_tls_displacement)
            throw std::runtime_error("Windows TEB TLS slot is unavailable");
        result.bytes[offset] = 0x65; // Windows GS is the TEB segment.
        for (unsigned index = 0; index < 4; ++index)
            result.bytes[offset + 5 + index] =
                static_cast<uint8_t>(teb_tls_displacement >> (index * 8));
        ++result.translated_thread_loads;
    }
    return result;
}

int TranslatePublishedGuestCodeInPlace(void* executable_code, void* writable_alias,
                                       size_t length) noexcept {
    if (!executable_code || !writable_alias || !length || length > 16 * 1024 * 1024)
        return -1;
    const auto* source = static_cast<const uint8_t*>(executable_code);
    auto* destination = static_cast<uint8_t*>(writable_alias);
    try {
        const std::vector<uint8_t> snapshot(source, source + length);
        if (std::memcmp(source, snapshot.data(), length) != 0 ||
            std::memcmp(destination, snapshot.data(), length) != 0)
            return -1;
        const auto translated = TranslatePublishedGuestCode(
            std::span<const uint8_t>(snapshot.data(), snapshot.size()),
            ResolveBionicFsSlot);
        // The producer must hold its code publication lock while this callback
        // runs. Recheck the views after decode before the single commit copy.
        if (std::memcmp(source, snapshot.data(), length) != 0 ||
            std::memcmp(destination, snapshot.data(), length) != 0)
            return -1;
        if (!std::equal(translated.bytes.begin(), translated.bytes.end(), snapshot.begin()))
            std::memcpy(destination, translated.bytes.data(), length);
        return 0;
    } catch (...) {
        return -1;
    }
}

} // namespace winand::guest
