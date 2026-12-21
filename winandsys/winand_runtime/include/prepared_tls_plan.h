#pragma once

#include "elf_image.h"

#include <array>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace winand::runtime {

// Compile-time NTTP magic tag for packed binary plan headers.
template <char... Chars>
struct PlanMagic final {
    static constexpr std::array<char, sizeof...(Chars)> kBytes{Chars...};
    static constexpr std::size_t kSize = sizeof...(Chars);

    [[nodiscard]] static constexpr bool Matches(std::span<const char> bytes) noexcept {
        if (bytes.size() < kSize) return false;
        for (std::size_t i = 0; i < kSize; ++i) {
            if (bytes[i] != kBytes[i]) return false;
        }
        return true;
    }

    template <typename ByteBuffer>
    static void AppendTo(ByteBuffer& output) {
        output.insert(output.end(), kBytes.begin(), kBytes.end());
    }
};

// Compile-time layout traits describing a packed WATLS format version.
template <std::uint32_t VersionValue,
          class MagicType,
          std::size_t HeaderBytes,
          std::size_t TlsRecordBytes,
          std::size_t ControlFlowRecordBytes,
          bool SupportsControlFlow,
          bool SupportsAdmission = false>
struct TlsPlanFormatTraits final {
    using Magic = MagicType;
    static constexpr std::uint32_t kVersion = VersionValue;
    static constexpr std::size_t kHeaderSize = HeaderBytes;
    static constexpr std::size_t kTlsRecordSize = TlsRecordBytes;
    static constexpr std::size_t kControlFlowRecordSize = ControlFlowRecordBytes;
    static constexpr bool kHasControlFlow = SupportsControlFlow;
    static constexpr bool kHasAdmission = SupportsAdmission;
    static constexpr std::size_t kDigestSize = 32;
    static constexpr std::size_t kMaxPayloadBytes = 256ULL * 1024ULL * 1024ULL;
    static constexpr std::size_t kMaxRecords = kMaxPayloadBytes / kTlsRecordSize;
    static constexpr std::size_t kMaxControlFlowRecords =
        kHasControlFlow ? (kMaxPayloadBytes / kControlFlowRecordSize) : 0;

    static constexpr std::size_t kSourceDigestOffset = kHasControlFlow ? 24 : 16;
    static constexpr std::size_t kTranslatedDigestOffset = kHasControlFlow ? 56 : 48;
    static constexpr std::size_t kPayloadDigestOffset = kHasControlFlow ? 88 : 80;

    static_assert(Magic::kSize == 8, "WATLS magic must be 8 bytes");
    static_assert(kHeaderSize == (kHasControlFlow ? 120 : 112) +
                      (kHasAdmission ? 8 : 0),
                  "WATLS header size mismatch");
};

using Watls005Traits = TlsPlanFormatTraits<
    5, PlanMagic<'W', 'A', 'T', 'L', 'S', '0', '0', '5'>, 112, 309, 0, false>;

using Watls006Traits = TlsPlanFormatTraits<
    6, PlanMagic<'W', 'A', 'T', 'L', 'S', '0', '0', '6'>, 120, 309, 32, true>;

inline constexpr std::uint32_t kGuestExecutionAdmissionPolicyVersion = 1;
inline constexpr std::uint32_t kGuestExecutionCoverageVerified = 1;

using Watls007Traits = TlsPlanFormatTraits<
    7, PlanMagic<'W', 'A', 'T', 'L', 'S', '0', '0', '7'>, 128, 309, 32, true, true>;

enum class PreparedControlFlowKind : std::uint8_t {
    call = 1,
    indirect_jump = 2,
    return_from_call = 3,
    direct_jump = 4,
    conditional_branch = 5,
    loop_branch = 6,
};

[[nodiscard]] constexpr bool IsValidPreparedControlFlowKind(std::uint8_t value) noexcept {
    return value >= static_cast<std::uint8_t>(PreparedControlFlowKind::call) &&
           value <= static_cast<std::uint8_t>(PreparedControlFlowKind::loop_branch);
}

#pragma pack(push, 1)
struct PreparedControlFlowRecord final {
    std::uint64_t address = 0;
    std::uint8_t kind = 0;
    std::uint8_t instruction_size = 0;
    std::uint8_t flags = 0;
    std::array<std::uint8_t, 5> reserved{};
    std::array<std::uint8_t, 15> original{};
    std::uint8_t padding = 0;
};
#pragma pack(pop)

static_assert(sizeof(PreparedControlFlowRecord) == 32,
              "PreparedControlFlowRecord must be 32 packed bytes");

struct PreparedControlFlowSite final {
    static constexpr std::uint8_t kFsOverrideFlag = 0x01;
    static constexpr std::uint8_t kGsOverrideFlag = 0x02;
    static constexpr std::uint8_t kAllowedFlagsMask = kFsOverrideFlag | kGsOverrideFlag;

    std::uint64_t address = 0;
    PreparedControlFlowKind kind = PreparedControlFlowKind::call;
    std::uint8_t instruction_size = 0;
    std::uint8_t flags = 0;
    std::array<std::uint8_t, 15> original{};

    [[nodiscard]] constexpr bool has_fs_override() const noexcept {
        return (flags & kFsOverrideFlag) != 0;
    }

    [[nodiscard]] constexpr bool has_gs_override() const noexcept {
        return (flags & kGsOverrideFlag) != 0;
    }
};

template <typename T>
concept PackedUnsignedScalar = std::is_trivially_copyable_v<T> && std::is_unsigned_v<T>;

template <PackedUnsignedScalar T>
[[nodiscard]] inline T ReadLittleEndian(std::span<const char> bytes,
                                        std::size_t offset) noexcept {
    T value = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        value |= static_cast<T>(static_cast<unsigned char>(bytes[offset + i])) << (i * 8);
    }
    return value;
}

template <PackedUnsignedScalar T, typename ByteBuffer>
inline void AppendLittleEndian(ByteBuffer& output, T value) {
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        output.push_back(static_cast<char>((value >> (i * 8)) & 0xffu));
    }
}

enum class GuestPlanValidationStatus : std::uint8_t {
    not_validated,
    valid,
    invalid,
    stale_source,
    unsupported_policy,
};

// Provenance produced only after the complete packed plan, source image,
// translated image (when present), and every record have passed validation.
// A valid result is independent of the number of records: an empty plan is
// distinguishable from a plan that was never parsed or validated.
struct GuestPlanValidation final {
    GuestPlanValidationStatus status = GuestPlanValidationStatus::not_validated;
    std::uint32_t format_version = 0;
    std::array<std::uint8_t, 32> source_sha256{};
    std::array<std::uint8_t, 32> translated_sha256{};
    std::array<std::uint8_t, 32> payload_sha256{};
    std::uint32_t policy_version = 0;
    std::uint32_t coverage_flags = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return status == GuestPlanValidationStatus::valid &&
            (format_version == Watls005Traits::kVersion ||
             format_version == Watls006Traits::kVersion ||
             format_version == Watls007Traits::kVersion);
    }

    [[nodiscard]] constexpr bool IsExecutionAdmissible() const noexcept {
        return IsValid() && format_version == Watls007Traits::kVersion &&
            policy_version == kGuestExecutionAdmissionPolicyVersion &&
            coverage_flags == kGuestExecutionCoverageVerified;
    }
};

struct PackedTlsPlan {
    // Zero means this object has not been populated by the validated parser.
    std::uint32_t format_version = 0;
    std::vector<winand::elf::Image::PreparedTlsPatch> patches;
    std::vector<uint64_t> gs_sites;
    std::vector<uint64_t> fs_sites;
    std::vector<uint64_t> syscall_sites;
    std::vector<PreparedControlFlowSite> control_flow_sites;
    GuestPlanValidation validation{};
};

struct PackedTlsPlanParseResult final {
    GuestPlanValidation validation{};
    std::optional<PackedTlsPlan> plan;
    std::string diagnostic;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return validation.IsValid() && plan.has_value();
    }
};

static_assert(!GuestPlanValidation{}.IsValid());
static_assert(
	GuestPlanValidation{}.status ==
	GuestPlanValidationStatus::not_validated);

// Validates policy-checked WATLS005-WATLS007 framing and hashes, decodes
// fixed-width records, and binds the plan to the optional same-size
// syscall-translated ELF image. WATLS006 extends WATLS005 with a verified,
// non-overlapping table of prepared control-flow sites; WATLS007 adds the
// source-bound executable-coverage admission policy (e.g., GS-relative
// indirect CALL/JMP) that must be dispatched through WUGE rather than treated
// as TLS memory accesses. Legacy plans (WATLS001-004) are rejected.
// Status-returning validation boundary for callers that need to distinguish an
// unattempted parse, malformed input, stale source bytes, and unsupported
// preparation policies. Allocation failures are not converted into parse
// statuses and may still propagate. A successful empty plan has status=valid
// and an engaged plan whose record collections are empty.
PackedTlsPlanParseResult TryParsePackedTlsPlan(
    std::span<const char> plan,
    std::span<const char> original,
    std::optional<std::span<const char>> translated_syscall_image = std::nullopt,
    std::chrono::steady_clock::duration* hash_time = nullptr);

// Compatibility API: returns the validated plan or throws std::runtime_error.
PackedTlsPlan ParsePackedTlsPlan(std::span<const char> plan,
                                 std::span<const char> original,
                                 std::optional<std::span<const char>> translated_syscall_image = std::nullopt,
                                 std::chrono::steady_clock::duration* hash_time = nullptr);

} // namespace winand::runtime
