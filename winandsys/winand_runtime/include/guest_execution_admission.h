#pragma once

#include "elf_image.h"

#include <optional>
#include <span>

namespace winand::runtime {

// Creates the execution capability only after both preparation plans have
// been parsed, source-bound, and checked for complete executable coverage.
// The executable span is the final byte sequence that Image will map (after
// authorized syscall/FIPS transformations).
class GuestExecutionAdmissionFactory final {
public:
    [[nodiscard]] static winand::elf::GuestExecutionAdmission Create(
        std::span<const char> tls_plan,
        std::span<const char> syscall_plan,
        std::span<const char> original,
        std::optional<std::span<const char>> translated_syscall_image,
        std::span<const char> executable,
        bool fips_translation_verified = false);
};

} // namespace winand::runtime
