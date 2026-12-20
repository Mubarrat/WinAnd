#pragma once

#include "elf_image.h"

#include <array>
#include <optional>
#include <span>
#include <vector>

namespace winand::runtime {

struct PreparedSyscallPlan {
    winand::elf::Image::SyscallEncoding encoding =
        winand::elf::Image::SyscallEncoding::prepared;
    std::vector<uint64_t> sites;
    std::vector<winand::elf::Image::FusedSyscallSite> fused_sites;
    std::array<unsigned char, 32> source_sha256{};
    bool executable_coverage_verified = false;
};

// Validates the v3 packed header and guest system-instruction policy,
// preparation-time executable-coverage proof,
// source/output hashes, every syscall record, translated instruction bytes,
// and all bytes outside authorized sites. `translated` is absent for an empty
// plan and present when syscall sites were rewritten.
PreparedSyscallPlan ParsePreparedSyscallPlan(
    std::span<const char> plan, std::span<const char> original,
    std::optional<std::span<const char>> translated,
    std::span<const uint64_t> expected_sites = {});

// Checks each declared site is in executable file-backed bytes and matches its
// syscall encoding. Completeness is established by the plan's coverage flag,
// which is emitted only after the preparation decoder scans executable code.
void ValidatePreparedSyscallRecords(
    std::span<const char> original, std::span<const uint64_t> sites,
    std::span<const winand::elf::Image::FusedSyscallSite> fused);

} // namespace winand::runtime
