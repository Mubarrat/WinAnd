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

std::vector<char> make_syscall_elf() {
    std::vector<char> image(256);
    std::memcpy(image.data(), "\x7f" "ELF\x02\x01\x01", 7);
    put_u16(image, 16, 3); // ET_DYN
    put_u16(image, 18, 62); // EM_X86_64
    put_u32(image, 20, 1);
    put_u64(image, 32, 64); // program-header table
    put_u16(image, 52, 64);
    put_u16(image, 54, 56);
    put_u16(image, 56, 1);
    put_u32(image, 64, 1); // PT_LOAD
    put_u32(image, 68, 5); // PF_R | PF_X
    put_u64(image, 72, 128);
    put_u64(image, 80, 0x1000);
    put_u64(image, 88, 0x1000);
    put_u64(image, 96, 128);
    put_u64(image, 104, 128);
    put_u64(image, 112, 4096);
    image[128] = static_cast<char>(0x0f);
    image[129] = static_cast<char>(0x05);
    return image;
}

void append_u64(std::vector<char>& bytes, std::uint64_t value) {
    const auto* first = reinterpret_cast<const char*>(&value);
    bytes.insert(bytes.end(), first, first + sizeof(value));
}

std::vector<char> make_tls_plan_with_syscall(
        std::span<const char> source, std::span<const char> translated,
        std::uint64_t address) {
    using namespace winand::runtime::test;
    std::vector<char> payload;
    append_u64(payload, address);
    std::vector<char> plan;
    winand::runtime::Watls007Traits::Magic::AppendTo(plan);
    AppendU32(plan, 0); // TLS records
    AppendU32(plan, 1); // syscall sites
    AppendU32(plan, 0); // control-flow records
    AppendU32(plan, 0); // reserved
    AppendHash(plan, winand::elf::BundleSha256(source));
    AppendHash(plan, winand::elf::BundleSha256(translated));
    AppendHash(plan, winand::elf::BundleSha256(payload));
    AppendU32(plan, winand::runtime::kGuestExecutionAdmissionPolicyVersion);
    AppendU32(plan, winand::runtime::kGuestExecutionCoverageVerified);
    plan.insert(plan.end(), payload.begin(), payload.end());
    return plan;
}

std::vector<char> make_syscall_plan(
        std::span<const char> source, std::span<const char> translated,
        std::uint64_t address, std::uint64_t file_offset) {
    using namespace winand::runtime::test;
    std::vector<char> payload;
    append_u64(payload, address);
    append_u64(payload, file_offset);
    AppendU32(payload, 0); // standalone syscall has no encoded syscall number
    payload.push_back(0); // not fused
    payload.push_back(2); // instruction size
    payload.push_back(0);
    payload.push_back(0);
    std::vector<char> plan;
    constexpr std::array<char, 8> magic{'W', 'A', 'S', 'Y', 'S', 'P', '0', '3'};
    plan.insert(plan.end(), magic.begin(), magic.end());
    AppendU32(plan, 3);
    AppendU32(plan, 1u << 1); // complete executable coverage
    AppendU32(plan, 1); // standalone syscall count
    AppendU32(plan, 0); // fused syscall count
    AppendHash(plan, winand::elf::BundleSha256(source));
    AppendHash(plan, winand::elf::BundleSha256(payload));
    AppendHash(plan, winand::elf::BundleSha256(translated));
    plan.insert(plan.end(), payload.begin(), payload.end());
    return plan;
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

    // A translated syscall sidecar is validated as preparation evidence, but
    // runtime maps the original source bytes and translates syscalls in the
    // generation-owned shadow. The two executable hashes must remain distinct.
    const auto syscall_source = make_syscall_elf();
    auto syscall_translated = syscall_source;
    syscall_translated[129] = static_cast<char>(0x0b);
    const auto tls_with_syscall = make_tls_plan_with_syscall(
        syscall_source, syscall_translated, 0x1000);
    const auto syscall_plan = make_syscall_plan(
        syscall_source, syscall_translated, 0x1000, 128);
    const auto source_mapped_admission = CreateAdmission(
        syscall_source, tls_with_syscall, syscall_plan, syscall_translated, syscall_source);
    require(source_mapped_admission.IsValid() &&
            source_mapped_admission.MatchesExecutable(syscall_source),
            "admission did not allow original source bytes with a verified translated syscall sidecar");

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
