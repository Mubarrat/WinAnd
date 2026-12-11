#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace winand::runtime {

} // namespace winand::runtime

namespace winand::elf { class Image; }

namespace winand::runtime {

enum class GuestAuxvType : std::uintptr_t {
    null_value = 0,
    program_headers = 3,
    program_header_entry_size = 4,
    program_header_count = 5,
    page_size = 6,
    base = 7,
    flags = 8,
    entry = 9,
    real_uid = 11,
    effective_uid = 12,
    real_gid = 13,
    effective_gid = 14,
    hardware_capabilities = 16,
    secure = 23,
    random_bytes = 25,
    hardware_capabilities_2 = 26,
    platform = 15,
    executable_filename = 31,
};

struct GuestAuxv {
    std::uintptr_t type;
    std::uintptr_t value;
};

struct GuestElfEntryInfo {
    std::uintptr_t entry_point;
    std::uintptr_t program_headers;
    std::uint16_t program_header_entry_size;
    std::uint16_t program_header_count;
    std::string executable_path;
};

// Builds the Linux x86-64 initial process stack in the caller-provided memory.
// Returns its 16-byte-aligned initial RSP, or throws if any input exceeds the
// bounds or the supplied stack cannot contain it.
void* BuildGuestInitialStack(std::span<std::byte> stack,
                             const std::vector<std::string>& arguments,
                             const std::vector<std::string>& environment,
                             const GuestElfEntryInfo& image);

// Runs a mapped Android x86-64 ELF process on an isolated Windows fiber.
// The guest is expected to terminate through Bionic exit; errors before
// entering the ELF return false with a diagnostic.
bool RunGuestElfProcess(winand::elf::Image& image,
                        const std::vector<std::string>& arguments,
                        const std::vector<std::string>& environment,
                        const std::string& executable_path,
                        std::wstring& error) noexcept;

} // namespace winand::runtime
