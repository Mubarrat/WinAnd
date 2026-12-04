#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>

namespace winand::elf {

inline bool IsFusibleGuestSyscall(std::span<const unsigned char> instruction,
                                 std::uint64_t address,
                                 std::span<const std::uint64_t> branch_targets) noexcept {
    if (instruction.size() != 7 || instruction[0] != 0xb8 ||
        instruction[5] != 0x0f || instruction[6] != 0x05 ||
        address > std::numeric_limits<std::uint64_t>::max() - instruction.size())
        return false;
    for (const auto target : branch_targets)
        if (target > address && target < address + instruction.size())
            return false;
    return true;
}

inline std::array<unsigned char, 7> BuildGuestSyscallCallPatch(std::uint64_t address,
                                                               std::uint64_t target) {
    if (address > std::numeric_limits<std::uint64_t>::max() - 5)
        throw std::runtime_error("Invalid guest syscall call site");
    const auto next = address + 5;
    if ((target >= next && target - next > INT32_MAX) ||
        (target < next && next - target > std::uint64_t{INT32_MAX} + 1))
        throw std::runtime_error("Guest syscall trampoline is outside rel32 range");
    const auto displacement = static_cast<std::uint32_t>(target - next);
    return {0xe8, static_cast<unsigned char>(displacement),
            static_cast<unsigned char>(displacement >> 8),
            static_cast<unsigned char>(displacement >> 16),
            static_cast<unsigned char>(displacement >> 24), 0x90, 0x90};
}

} // namespace winand::elf
