#include "guest_fips.h"

#include <iostream>

namespace {

using namespace winand::elf;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void Write(std::vector<char>& image, size_t offset, uint64_t value, size_t width) {
    for (size_t i = 0; i < width; ++i)
        image[offset + i] = static_cast<char>(value >> (8 * i));
}

std::vector<char> Fixture() {
    std::vector<char> image(512);
    std::memcpy(image.data(), "\x7f" "ELF\x02\x01\x01", 7);
    Write(image, 16, 3, 2);
    Write(image, 18, 62, 2);
    Write(image, 32, 64, 8);
    Write(image, 54, 56, 2);
    Write(image, 56, 1, 2);
    Write(image, 64, 1, 4);
    Write(image, 68, 5, 4);
    Write(image, 96, image.size(), 8);
    Write(image, 104, image.size(), 8);
    std::fill(image.begin() + 160, image.begin() + 192, 1);
    std::fill(image.begin() + 240, image.begin() + 244, 2);
    return image;
}

struct Patch {
    uint64_t address;
    std::vector<unsigned char> expected, replacement;
};

template<class Function>
void Reject(Function function) {
    try { function(); }
    catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Invalid FIPS preparation was accepted");
}

void TestRebase() {
    auto original = Fixture();
    FipsLayout layout{160, 192, 256, std::pair<uint64_t, uint64_t>{240, 244}};
    const FipsDigest before{0x7d, 0x1f, 0x5a, 0x5e, 0xd3, 0x6d, 0x4b, 0xe2, 0x5a, 0x39, 0x06, 0x10, 0xdf, 0xa8, 0x31, 0xa8, 0x1c, 0xa0, 0x1f, 0x01, 0xe5, 0xe3, 0xf3, 0xc8, 0x39, 0x9e, 0x1d, 0x56, 0x78, 0xeb, 0xfe, 0x72},
                     after{0xa7, 0x43, 0x20, 0xbc, 0xf1, 0xf8, 0xba, 0x90, 0x62, 0x1f, 0x3e, 0x10, 0xca, 0x0e, 0xfd, 0x63, 0x10, 0x0c, 0xb4, 0xb7, 0x97, 0xba, 0x02, 0x9f, 0x83, 0x36, 0xbc, 0x58, 0x18, 0x65, 0x26, 0x54};
    std::memcpy(original.data() + 256, before.data(), before.size());
    auto executable = original;
    executable[160] = 3; // A previously validated syscall artifact change.
    const std::vector<Patch> patches{{161, {1}, {4}}};
    const auto rebound = RebaseFipsImage(original, executable, layout, patches, before, after, BoringCryptoHmac);
    Require(rebound[160] == 3 && rebound[161] == 1, "TLS branch must be applied only by the ELF loader");
    Require(std::memcmp(rebound.data() + 256, before.data(), before.size()) == 0,
        "Mapped-image FIPS digest must remain source-identical while translation is shadow-only");
    auto comparison = executable;
    std::memcpy(comparison.data() + 256, before.data(), before.size());
    Require(rebound == comparison, "Unrelated image bytes were modified");
    Reject([&] { RebaseFipsImage(original, executable, layout, patches, before, before, BoringCryptoHmac); });
    auto damaged = original;
    damaged[256] ^= 1;
    Reject([&] { RebaseFipsImage(damaged, executable, layout, patches, before, after, BoringCryptoHmac); });
    Reject([&] { RebaseFipsImage(original, executable, layout,
        std::vector<Patch>{{161, {2}, {4}}}, before, after, BoringCryptoHmac); });
    Reject([&] { RebaseFipsImage(original, executable, layout,
        std::vector<Patch>{{161, {1}, {1}}, {161, {1}, {4}}}, before, after, BoringCryptoHmac); });
    auto overlapping = layout;
    overlapping.expected = 160;
    Reject([&] { RebaseFipsImage(original, executable, overlapping, patches, before, after, BoringCryptoHmac); });
    Write(original, 68, 7, 4);
    Reject([&] { RebaseFipsImage(original, executable, layout, patches, before, after, BoringCryptoHmac); });
}

void TestFusedSyscallSourceAuthority() {
    auto original = Fixture();
    constexpr uint64_t syscall_address = 168;
    const std::array<unsigned char, 7> instruction{0xb8, 60, 0, 0, 0, 0x0f, 0x05};
    std::memcpy(original.data() + syscall_address, instruction.data(), instruction.size());
    const FipsLayout layout{160, 192, 256, std::pair<uint64_t, uint64_t>{240, 244}};
    const std::vector<FipsRange> ranges{
        FipsFileRange(original, layout.text_start, layout.text_end - layout.text_start, true),
        FipsFileRange(original, layout.rodata->first, layout.rodata->second - layout.rodata->first)};
    const auto before = BoringCryptoHmac(original, ranges);
    std::memcpy(original.data() + 256, before.data(), before.size());

    auto after_image = original;
    after_image[180] = 4;
    const auto after = BoringCryptoHmac(after_image, ranges);
    const auto rebased = RebaseFipsImage(original, original, layout,
        std::vector<Patch>{{180, {1}, {4}}}, before, after, BoringCryptoHmac);
    auto rebound = original;
    std::memcpy(rebound.data() + 256, rebased.data() + 256, after.size());
    Require(rebound[syscall_address + 5] == 0x0f &&
            rebound[syscall_address + 6] == 0x05,
            "FIPS rebasing must preserve the original fused syscall bytes");
    Require(std::memcmp(rebound.data() + 256, before.data(), before.size()) == 0,
            "FIPS self-test must hash the unchanged mapped ELF, not translated shadow bytes");
}

void TestRejectMalformedHmacRanges() {
    const std::vector<char> image(8, 0);
    Reject([&] { (void)BoringCryptoHmac(image, {{7, 2}}); });
    Reject([&] { (void)BoringCryptoHmac(image, {{UINT64_MAX, 1}}); });
}

} // namespace

void check_fips_integrity() {
    TestRebase();
    TestFusedSyscallSourceAuthority();
    TestRejectMalformedHmacRanges();
}
