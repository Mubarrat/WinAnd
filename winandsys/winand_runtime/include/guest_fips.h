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
    const FipsDigest& after, Hmac hmac) {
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
    // Undo the projected TLS changes: WUGE executes those replacements from
    // generation-owned shadows and deliberately leaves the mapped ELF bytes
    // source-identical. BoringCrypto hashes its mapped text/rodata ranges, not
    // the translated shadow, so its in-image expected digest must remain the
    // source digest. `after` is still verified above as the translation-plan
    // integrity check; it is not the digest visible to the guest self-test.
    for (const auto range : changed)
        std::memcpy(projected.data() + range.offset, executable.data() + range.offset, range.size);
    std::memcpy(projected.data() + expected.offset, before.data(), before.size());
    return projected;
}

} // namespace winand::elf
