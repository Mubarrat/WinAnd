#pragma once

#include "elf_image.h"

#include <chrono>
#include <optional>
#include <span>
#include <vector>

namespace winand::runtime {

struct PackedTlsPlan {
    std::vector<winand::elf::Image::PreparedTlsPatch> patches;
    std::vector<uint64_t> gs_sites;
    std::vector<uint64_t> fs_sites;
    std::vector<uint64_t> syscall_sites;
};

// Validates policy-checked WATLS005 framing and hashes, decodes
// fixed-width records, and binds the plan to the optional same-size
// syscall-translated ELF image. Legacy WATLS plans are rejected because they
// do not bind the documented GuestThreadState lookup helper.
PackedTlsPlan ParsePackedTlsPlan(std::span<const char> plan,
                                 std::span<const char> original,
                                 std::optional<std::span<const char>> translated_syscall_image = std::nullopt,
                                 std::chrono::steady_clock::duration* hash_time = nullptr);

} // namespace winand::runtime
