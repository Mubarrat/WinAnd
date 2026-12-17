#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace winand::guest {

// The prepared syscall sidecar commits to the preparation-time executable
// instruction scan and the policy for guest system transitions. Keep the
// identity shared by its writer and every consumer so stale plan formats fail
// closed consistently.
inline constexpr std::array<char, 8> kPreparedSyscallPlanMagic{
    'W', 'A', 'S', 'Y', 'S', 'P', '0', '3'};
inline constexpr uint32_t kPreparedSyscallPlanVersion = 3;

inline constexpr std::array<uint8_t, 2> kGuestSyscallGatewayTrap{0x0f, 0x0b};

constexpr char LowerAscii(char value) noexcept {
    return value >= 'A' && value <= 'Z'
        ? static_cast<char>(value - 'A' + 'a') : value;
}

constexpr bool IsGuestSoftwareInterruptMnemonic(std::string_view mnemonic) noexcept {
    constexpr std::array<std::string_view, 5> unsupported{
        "int", "int1", "int3", "into", "icebp"};
    for (const auto candidate : unsupported) {
        if (mnemonic.size() != candidate.size()) continue;
        std::size_t index = 0;
        for (; index < candidate.size(); ++index) {
            if (LowerAscii(mnemonic[index]) != candidate[index]) break;
        }
        if (index == candidate.size()) return true;
    }
    return false;
}

constexpr bool IsGuestSystemTransitionMnemonic(std::string_view mnemonic) noexcept {
    constexpr std::array<std::string_view, 5> unsupported{
        "sysenter", "sysexit", "sysexitq", "sysret", "sysretq"};
    for (const auto candidate : unsupported) {
        if (mnemonic.size() != candidate.size()) continue;
        std::size_t index = 0;
        for (; index < candidate.size(); ++index) {
            if (LowerAscii(mnemonic[index]) != candidate[index]) break;
        }
        if (index == candidate.size()) return true;
    }
    return false;
}

constexpr bool ContainsGuestSoftwareInterruptMnemonic(std::string_view text) noexcept {
    for (std::size_t start = 0; start < text.size(); ++start) {
        if (start && text[start - 1] != ' ' && text[start - 1] != '\t' &&
            text[start - 1] != '\r' && text[start - 1] != '\n') continue;
        for (std::size_t end = start + 1; end <= text.size(); ++end) {
            if (end < text.size() && text[end] != ' ' && text[end] != '\t' &&
                text[end] != '\r' && text[end] != '\n') continue;
            if (IsGuestSoftwareInterruptMnemonic(text.substr(start, end - start)))
                return true;
            break;
        }
    }
    return false;
}

constexpr bool ContainsGuestSystemTransitionMnemonic(std::string_view text) noexcept {
    for (std::size_t start = 0; start < text.size(); ++start) {
        if (start && text[start - 1] != ' ' && text[start - 1] != '\t' &&
            text[start - 1] != '\r' && text[start - 1] != '\n') continue;
        for (std::size_t end = start + 1; end <= text.size(); ++end) {
            if (end < text.size() && text[end] != ' ' && text[end] != '\t' &&
                text[end] != '\r' && text[end] != '\n') continue;
            if (IsGuestSystemTransitionMnemonic(text.substr(start, end - start)))
                return true;
            break;
        }
    }
    return false;
}

constexpr bool IsExactGuestSyscall(std::span<const uint8_t> bytes) noexcept {
    return bytes.size() == 2 && bytes[0] == 0x0f && bytes[1] == 0x05;
}

constexpr bool EmitGuestSyscallGatewayTrap(
        std::span<const uint8_t> source,
        std::span<uint8_t> destination) noexcept {
    if (!IsExactGuestSyscall(source) || destination.size() != 2) return false;
    destination[0] = kGuestSyscallGatewayTrap[0];
    destination[1] = kGuestSyscallGatewayTrap[1];
    return true;
}

} // namespace winand::guest
