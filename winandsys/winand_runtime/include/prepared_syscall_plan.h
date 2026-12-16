#pragma once

#include "elf_image.h"

#include <optional>
#include <span>
#include <vector>

namespace winand::runtime {

struct PreparedSyscallPlan {
    winand::elf::Image::SyscallEncoding encoding =
        winand::elf::Image::SyscallEncoding::prepared;
    std::vector<uint64_t> sites;
    std::vector<winand::elf::Image::FusedSyscallSite> fused_sites;
};

// Validates the packed header, source/output hashes, every syscall record,
// translated instruction bytes, and all bytes outside authorized sites.
// `translated` must be absent for an empty plan and present otherwise.
PreparedSyscallPlan ParsePreparedSyscallPlan(
    std::span<const char> plan, std::span<const char> original,
    std::optional<std::span<const char>> translated,
    std::span<const uint64_t> expected_sites = {});

} // namespace winand::runtime
