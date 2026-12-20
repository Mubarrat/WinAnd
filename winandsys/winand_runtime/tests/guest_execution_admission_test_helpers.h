#pragma once

#include "guest_execution_admission.h"
#include "elf_bundle.h"
#include "prepared_tls_plan.h"
#include "winand/guest_syscall_instruction.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace winand::runtime::test {

inline void AppendU32(std::vector<char>& bytes, std::uint32_t value) {
    for (unsigned index = 0; index < 4; ++index)
        bytes.push_back(static_cast<char>((value >> (index * 8)) & 0xff));
}

inline void AppendHash(std::vector<char>& bytes,
                       const std::array<unsigned char, 32>& digest) {
    bytes.insert(bytes.end(), reinterpret_cast<const char*>(digest.data()),
                 reinterpret_cast<const char*>(digest.data() + digest.size()));
}

inline std::vector<char> CreateVerifiedEmptySyscallPlan(std::span<const char> source) {
    const auto source_hash = winand::elf::BundleSha256(source);
    const auto empty_hash = winand::elf::BundleSha256(std::span<const char>{});
    std::vector<char> syscalls;
    syscalls.reserve(120);
    constexpr std::array<char, 8> magic{'W', 'A', 'S', 'Y', 'S', 'P', '0', '3'};
    syscalls.insert(syscalls.end(), magic.begin(), magic.end());
    AppendU32(syscalls, 3); // prepared syscall plan version
    AppendU32(syscalls, 1u << 1); // complete executable coverage, no records
    AppendU32(syscalls, 0);
    AppendU32(syscalls, 0);
    AppendHash(syscalls, source_hash);
    AppendHash(syscalls, empty_hash);
    AppendHash(syscalls, source_hash);
    return syscalls;
}

inline winand::elf::GuestExecutionAdmission CreateAdmission(
    std::span<const char> source, std::span<const char> tls_plan,
    std::span<const char> syscall_plan,
    std::optional<std::span<const char>> translated_syscall_image,
    std::span<const char> executable,
    bool fips_translation_verified = false) {
    return GuestExecutionAdmissionFactory::Create(
        tls_plan, syscall_plan, source, translated_syscall_image, executable,
        fips_translation_verified);
}

inline std::vector<char> CreateVerifiedEmptyTlsPlan(std::span<const char> source) {
    const auto source_hash = winand::elf::BundleSha256(source);
    const auto empty_hash = winand::elf::BundleSha256(std::span<const char>{});
    std::vector<char> tls;
    tls.reserve(winand::runtime::Watls007Traits::kHeaderSize);
    winand::runtime::Watls007Traits::Magic::AppendTo(tls);
    AppendU32(tls, 0); // TLS records
    AppendU32(tls, 0); // WATLS syscall records
    AppendU32(tls, 0); // control-flow records
    AppendU32(tls, 0); // reserved
    AppendHash(tls, source_hash);
    AppendHash(tls, source_hash);
    AppendHash(tls, empty_hash);
    AppendU32(tls, kGuestExecutionAdmissionPolicyVersion);
    AppendU32(tls, kGuestExecutionCoverageVerified);
    return tls;
}

inline winand::elf::GuestExecutionAdmission CreateVerifiedEmptyAdmission(
    std::span<const char> source) {
    const auto tls = CreateVerifiedEmptyTlsPlan(source);
    const auto syscalls = CreateVerifiedEmptySyscallPlan(source);
    return CreateAdmission(source, tls, syscalls, std::nullopt, source);
}

} // namespace winand::runtime::test
