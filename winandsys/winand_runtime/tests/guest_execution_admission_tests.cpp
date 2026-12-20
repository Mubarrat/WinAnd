#include "guest_execution_admission_test_helpers.h"
#include "elf_image.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void put_u16(std::span<char> bytes, std::size_t offset, std::uint16_t value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

void put_u32(std::span<char> bytes, std::size_t offset, std::uint32_t value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

void put_u64(std::span<char> bytes, std::size_t offset, std::uint64_t value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

std::array<char, 64> make_minimal_elf_identity() {
    std::array<char, 64> image{};
    std::memcpy(image.data(), "\x7f" "ELF", 4);
    image[4] = 2; // ELFCLASS64
    image[5] = 1; // little endian
    image[6] = 1; // ELF version
    put_u16(image, 16, 3); // ET_DYN
    put_u16(image, 18, 62); // EM_X86_64
    put_u32(image, 20, 1);
    put_u64(image, 32, image.size()); // empty program-header table at EOF
    put_u16(image, 52, 64);
    put_u16(image, 54, 56);
    put_u16(image, 56, 0);
    return image;
}

void admission_binds_empty_plans_to_source_and_executable() {
    using namespace winand::runtime::test;
    const auto source = make_minimal_elf_identity();
    const auto tls = CreateVerifiedEmptyTlsPlan(source);
    const auto syscalls = CreateVerifiedEmptySyscallPlan(source);

    const auto admission = CreateAdmission(source, tls, syscalls, std::nullopt, source);
    require(admission.IsValid(), "verified empty plans did not produce a valid admission");
    require(admission.MatchesSourceDigest(winand::elf::BundleSha256(source)),
            "admission did not bind the original source digest");
    require(admission.MatchesExecutable(source),
            "admission did not bind the final executable bytes");
    require(!admission.MatchesExecutable(std::span<const char>(source).first(63)),
            "admission accepted a truncated executable image");

    auto stale_source = source;
    stale_source[8] ^= 1;
    bool stale_rejected = false;
    try {
        (void)CreateAdmission(stale_source, tls, syscalls, std::nullopt, stale_source);
    } catch (const std::runtime_error&) {
        stale_rejected = true;
    }
    require(stale_rejected, "admission accepted plans from a different source image");

    auto unauthorized_executable = source;
    unauthorized_executable[8] ^= 1;
    bool unauthorized_rejected = false;
    try {
        (void)CreateAdmission(source, tls, syscalls, std::nullopt,
                              unauthorized_executable);
    } catch (const std::runtime_error&) {
        unauthorized_rejected = true;
    }
    require(unauthorized_rejected,
            "admission accepted executable bytes outside the authorized translation");

    bool missing_admission_rejected = false;
    try {
        const winand::elf::Image unadmitted(source, {});
    } catch (const std::runtime_error& error) {
        missing_admission_rejected =
            std::string_view(error.what()).find("admission is missing") != std::string_view::npos;
    }
    require(missing_admission_rejected,
            "ELF image construction accepted a missing execution-admission capability");
}

} // namespace

int main() {
    try {
        admission_binds_empty_plans_to_source_and_executable();
        std::cout << "guest execution admission contract passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
