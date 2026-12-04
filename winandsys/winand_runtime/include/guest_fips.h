#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "winand/guest_syscall_fast_path.h"

namespace winand::elf {

using FipsDigest = std::array<unsigned char, 32>;
struct FipsRange { size_t offset, size; };
FipsDigest BoringCryptoHmac(std::span<const char> image, const std::vector<FipsRange>& ranges);

struct FipsLayout {
    uint64_t text_start, text_end, expected;
    std::optional<std::pair<uint64_t, uint64_t>> rodata;
};

inline FipsRange FipsFileRange(std::span<const char> image, uint64_t address,
                               uint64_t size, bool executable = false) {
    const auto number = [&](size_t pos, size_t width) {
        if (pos > image.size() || width > image.size() - pos)
            throw std::runtime_error("Truncated BoringCrypto ELF header");
        uint64_t value = 0;
        for (size_t i = 0; i < width; ++i)
            value |= uint64_t(static_cast<unsigned char>(image[pos + i])) << (8 * i);
        return value;
    };
    if (image.size() < 64 || std::memcmp(image.data(), "\x7f" "ELF\x02\x01\x01", 7) ||
        number(16, 2) != 3 || number(18, 2) != 62 || !size ||
        address >= 256ull * 1024 * 1024 || size > 256ull * 1024 * 1024 - address)
        throw std::runtime_error("Invalid BoringCrypto ELF range");
    const auto phoff = number(32, 8), stride = number(54, 2), count = number(56, 2);
    if (stride != 56 || phoff > image.size() || count > (image.size() - phoff) / stride)
        throw std::runtime_error("Invalid BoringCrypto ELF program headers");
    std::optional<FipsRange> result;
    for (uint64_t i = 0; i < count; ++i) {
        const auto pos = static_cast<size_t>(phoff + i * stride);
        if (number(pos, 4) != 1) continue;
        const auto flags = number(pos + 4, 4), offset = number(pos + 8, 8);
        const auto start = number(pos + 16, 8), extent = number(pos + 32, 8);
        if (offset > image.size() || extent > image.size() - offset || extent > number(pos + 40, 8))
            throw std::runtime_error("Invalid BoringCrypto ELF load segment");
        if (address < start || address - start > extent || size > extent - (address - start)) continue;
        if (result || !(flags & 4) || (flags & 2) || (executable && !(flags & 1)))
            throw std::runtime_error("BoringCrypto integrity range is mutable or ambiguous");
        result = FipsRange{static_cast<size_t>(offset + address - start), static_cast<size_t>(size)};
    }
    if (!result) throw std::runtime_error("BoringCrypto integrity range is not file-backed");
    return *result;
}

// Build the exact fused-syscall bytes the ELF loader installs. Staging uses
// this projection when it records the transformed HMAC, and runtime uses the
// same validation and patch builder before selecting that HMAC.
template<class Sites>
std::vector<char> ProjectFusedSyscallCalls(std::span<const char> original,
    std::span<const char> executable, const Sites& sites, uint64_t syscall_area) {
    if (original.size() != executable.size())
        throw std::runtime_error("Invalid fused guest syscall image size");
    std::vector<char> projected(executable.begin(), executable.end());
    for (size_t i = 0; i < sites.size(); ++i) {
        const auto address = sites[i].address;
        const auto number = sites[i].number;
        if (i > (UINT64_MAX - syscall_area) / 16)
            throw std::runtime_error("Guest syscall stub area overflows ELF");
        const auto range = FipsFileRange(original, address, 7, true);
        const auto* source = reinterpret_cast<const unsigned char*>(original.data() + range.offset);
        const auto* prepared = reinterpret_cast<const unsigned char*>(executable.data() + range.offset);
        uint32_t encoded_number{};
        std::memcpy(&encoded_number, source + 1, sizeof(encoded_number));
        if (source[0] != 0xb8 || encoded_number != number || source[5] != 0x0f || source[6] != 0x05 ||
            std::memcmp(source, prepared, 5) || prepared[5] != 0x0f || prepared[6] != 0x0b)
            throw std::runtime_error("Fused guest syscall bytes do not match the validated plan");
        const auto patch = BuildGuestSyscallCallPatch(address, syscall_area + i * 16);
        std::memcpy(projected.data() + range.offset, patch.data(), patch.size());
    }
    return projected;
}

inline bool FipsOverlap(FipsRange a, FipsRange b) {
    return a.offset < b.offset + b.size && b.offset < a.offset + a.size;
}

// The input executable has already passed the syscall byte-difference check.
// Project only the declared TLS branch changes, never hash arbitrary mapped
// memory. The returned copy changes the expected field only; the normal ELF
// loader still installs and validates the TLS branches and thunks.
template<class Patches, class Hmac>
std::vector<char> RebaseFipsImage(std::span<const char> original, std::span<const char> executable,
    const FipsLayout& layout, const Patches& patches, const FipsDigest& before,
    const FipsDigest& after, Hmac hmac, bool fs_hardware = false) {
    if (original.size() != executable.size() || layout.text_end <= layout.text_start)
        throw std::runtime_error("Invalid BoringCrypto integrity layout");
    std::vector<FipsRange> ranges{FipsFileRange(original, layout.text_start,
        layout.text_end - layout.text_start, true)};
    if (layout.rodata) {
        const auto [start, end] = *layout.rodata;
        if (end <= start) throw std::runtime_error("Invalid BoringCrypto rodata range");
        ranges.push_back(FipsFileRange(original, start, end - start));
        if (FipsOverlap(ranges[0], ranges[1]))
            throw std::runtime_error("Overlapping BoringCrypto integrity ranges");
    }
    const auto expected = FipsFileRange(original, layout.expected, before.size());
    for (const auto range : ranges)
        if (FipsOverlap(range, expected)) throw std::runtime_error("BoringCrypto hash overlaps protected range");
    if (std::memcmp(original.data() + expected.offset, before.data(), before.size()) ||
        std::memcmp(executable.data() + expected.offset, before.data(), before.size()) ||
        hmac(original, ranges) != before)
        throw std::runtime_error("Original BoringCrypto integrity hash mismatch");
    std::vector<char> projected(executable.begin(), executable.end());
    std::vector<FipsRange> changed;
    changed.reserve(patches.size());
    for (const auto& patch : patches) {
        if constexpr (requires { patch.fs; }) {
            if (fs_hardware && patch.fs) continue;
        }
        const auto size = [&] {
            if constexpr (requires { patch.expected_size; }) return static_cast<size_t>(patch.expected_size);
            else return patch.expected.size();
        }();
        const auto replacement_size = [&] {
            if constexpr (requires { patch.replacement_size; }) return static_cast<size_t>(patch.replacement_size);
            else return patch.replacement.size();
        }();
        if (!size || size != replacement_size) throw std::runtime_error("Invalid BoringCrypto TLS patch");
        const auto range = FipsFileRange(original, patch.address, size, true);
        if (FipsOverlap(range, expected) ||
            std::memcmp(projected.data() + range.offset, patch.expected.data(), size) ||
            std::memcmp(original.data() + range.offset, patch.expected.data(), size))
            throw std::runtime_error("Unexpected BoringCrypto TLS patch");
        std::memcpy(projected.data() + range.offset, patch.replacement.data(), size);
        changed.push_back(range);
    }
    std::ranges::sort(changed, {}, &FipsRange::offset);
    for (size_t i = 1; i < changed.size(); ++i)
        if (FipsOverlap(changed[i - 1], changed[i])) throw std::runtime_error("Overlapping BoringCrypto TLS patches");
    if (hmac(projected, ranges) != after)
        throw std::runtime_error("Prepared BoringCrypto integrity hash mismatch");
    // Undo the projected TLS changes: the loader will validate and apply them.
    for (const auto range : changed)
        std::memcpy(projected.data() + range.offset, executable.data() + range.offset, range.size);
    std::memcpy(projected.data() + expected.offset, after.data(), after.size());
    return projected;
}

} // namespace winand::elf
