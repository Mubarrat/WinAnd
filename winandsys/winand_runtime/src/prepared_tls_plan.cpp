#include "prepared_tls_plan.h"

#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

namespace winand::runtime {
namespace {

class PlanValidationError final : public std::runtime_error {
public:
    PlanValidationError(GuestPlanValidationStatus status, const char* message)
        : std::runtime_error(message), status_(status) {}

    [[nodiscard]] GuestPlanValidationStatus status() const noexcept {
        return status_;
    }

private:
    GuestPlanValidationStatus status_;
};

class TlsPlanParser final {
public:
    static PackedTlsPlan Parse(
        std::span<const char> plan,
        std::span<const char> original,
        std::optional<std::span<const char>> translated_syscall_image,
        std::chrono::steady_clock::duration* hash_time) {
        if (plan.size() < Watls005Traits::kHeaderSize)
            throw std::runtime_error("Invalid packed guest TLS header");

        if (Watls007Traits::Magic::Matches(plan)) {
            return ParseFormat<Watls007Traits>(
                plan, original, translated_syscall_image, hash_time);
        }
        if (Watls006Traits::Magic::Matches(plan)) {
            return ParseFormat<Watls006Traits>(
                plan, original, translated_syscall_image, hash_time);
        }
        if (Watls005Traits::Magic::Matches(plan)) {
            return ParseFormat<Watls005Traits>(
                plan, original, translated_syscall_image, hash_time);
        }
        throw PlanValidationError(GuestPlanValidationStatus::unsupported_policy,
            "Unsupported packed guest TLS plan; regenerate it with WATLS007");
    }

private:
    using Digest = std::array<unsigned char, 32>;

    static Digest ComputeSha256(std::span<const char> bytes) {
        if (bytes.size() > std::numeric_limits<ULONG>::max())
            throw std::runtime_error("ELF exceeds the prepared TLS hash size limit");
        Digest digest{};
        const auto status = BCryptHash(
            BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
            reinterpret_cast<unsigned char*>(const_cast<char*>(bytes.data())),
            static_cast<ULONG>(bytes.size()), digest.data(),
            static_cast<ULONG>(digest.size()));
        if (status < 0) throw std::runtime_error("Cannot hash prepared TLS input");
        return digest;
    }

    static bool DigestMatches(std::span<const char> plan,
                              std::size_t offset,
                              const Digest& digest) noexcept {
        return std::memcmp(plan.data() + offset, digest.data(), digest.size()) == 0;
    }

    static std::vector<winand::elf::Image::PreparedTlsPatch> ReadTlsRecords(
        std::span<const char> payload,
        std::size_t count,
        std::size_t record_size) {
        if (count > payload.size() / record_size || count * record_size != payload.size())
            throw std::runtime_error("Invalid prepared TLS record payload size");

        std::vector<winand::elf::Image::PreparedTlsPatch> result;
        result.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
            const auto record = payload.subspan(index * record_size, record_size);
            const auto* bytes = reinterpret_cast<const unsigned char*>(record.data());
            const uint8_t is_fs = bytes[16];
            const uint8_t instruction_size = bytes[17];
            const uint8_t thunk_size = bytes[18];
            if (is_fs > 1 || instruction_size < 5 || instruction_size > 15 ||
                thunk_size < sizeof(uintptr_t))
                throw std::runtime_error("Invalid prepared TLS template record");

            winand::elf::Image::PreparedTlsPatch patch{};
            patch.address = ReadLittleEndian<std::uint64_t>(record, 0);
            patch.thunk_address = ReadLittleEndian<std::uint64_t>(record, 8);
            patch.fs = is_fs != 0;
            patch.expected_size = instruction_size;
            patch.replacement_size = instruction_size;
            patch.thunk_size = thunk_size;
            patch.index_offset = bytes[19];
            patch.slot_offset = bytes[20];
            const uint8_t record_flags = bytes[308];
            patch.api_lookup = (record_flags & 0x01) != 0;
            patch.segment_base = (record_flags & 0x02) != 0;
            patch.helper_offset = bytes[307];
            if ((record_flags & ~0x03u) ||
                (patch.api_lookup && patch.helper_offset == 0) ||
                (!patch.api_lookup && patch.helper_offset != 0) ||
                (patch.segment_base && !patch.api_lookup) ||
                bytes[19] != 0 || bytes[20] != 0)
                throw std::runtime_error("Invalid prepared TLS API lookup record");
            if (!patch.api_lookup)
                throw std::runtime_error(
                    "Prepared TLS record does not resolve GuestThreadState through the Windows TLS API");
            std::memcpy(patch.expected.data(), bytes + 21, instruction_size);
            std::memcpy(patch.replacement.data(), bytes + 36, instruction_size);
            std::memcpy(patch.thunk.data(), bytes + 51, thunk_size);
            if (patch.helper_offset > patch.thunk_size - sizeof(uintptr_t))
                throw std::runtime_error("Prepared TLS API helper fixup is outside its thunk");
            uintptr_t helper_placeholder = 1;
            std::memcpy(&helper_placeholder, patch.thunk.data() + patch.helper_offset,
                        sizeof(helper_placeholder));
            if (helper_placeholder != 0)
                throw std::runtime_error("Prepared TLS API helper placeholder is not zero");
            result.push_back(std::move(patch));
        }
        return result;
    }

    static std::vector<PreparedControlFlowSite> ReadControlFlowRecords(
        std::span<const char> payload,
        std::size_t count) {
        constexpr std::size_t kRecordSize = sizeof(PreparedControlFlowRecord);
        if (count > payload.size() / kRecordSize || count * kRecordSize != payload.size())
            throw std::runtime_error("Invalid prepared control-flow payload size");

        std::vector<PreparedControlFlowSite> result;
        result.reserve(count);
        std::uint64_t previous_end = 0;
        for (std::size_t index = 0; index < count; ++index) {
            PreparedControlFlowRecord record{};
            std::memcpy(&record, payload.data() + index * kRecordSize, kRecordSize);

            if (!IsValidPreparedControlFlowKind(record.kind))
                throw std::runtime_error("Invalid prepared control-flow record kind");
            if (record.instruction_size == 0 ||
                record.instruction_size > record.original.size())
                throw std::runtime_error("Invalid prepared control-flow instruction length");
            if ((record.flags & ~PreparedControlFlowSite::kAllowedFlagsMask) != 0 ||
                (record.flags == PreparedControlFlowSite::kAllowedFlagsMask))
                throw std::runtime_error("Invalid prepared control-flow segment flags");
            if (record.padding != 0 ||
                !std::all_of(record.reserved.begin(), record.reserved.end(),
                             [](std::uint8_t b) { return b == 0; }))
                throw std::runtime_error("Non-zero reserved byte in prepared control-flow record");
            if (!std::all_of(record.original.begin() + record.instruction_size,
                             record.original.end(),
                             [](std::uint8_t b) { return b == 0; }))
                throw std::runtime_error("Non-zero trailing instruction byte in control-flow record");
            if (record.instruction_size > std::numeric_limits<std::uint64_t>::max() - record.address)
                throw std::runtime_error("Prepared control-flow address range overflows");
            if (index > 0 && record.address < previous_end)
                throw std::runtime_error("Prepared control-flow records are unsorted or overlapping");

            PreparedControlFlowSite site{};
            site.address = record.address;
            site.kind = static_cast<PreparedControlFlowKind>(record.kind);
            site.instruction_size = record.instruction_size;
            site.flags = record.flags;
            site.original = record.original;
            previous_end = site.address + site.instruction_size;
            result.push_back(site);
        }
        return result;
    }

    static void ValidateNoOverlap(
        const std::vector<winand::elf::Image::PreparedTlsPatch>& patches,
        const std::vector<PreparedControlFlowSite>& control_flow) {
        if (patches.empty() || control_flow.empty()) return;
        struct Range { std::uint64_t begin; std::uint64_t end; };
        std::vector<Range> tls_ranges;
        tls_ranges.reserve(patches.size());
        for (const auto& patch : patches) {
            if (patch.expected_size > std::numeric_limits<std::uint64_t>::max() - patch.address)
                throw std::runtime_error("Prepared TLS address range overflows");
            tls_ranges.push_back({patch.address, patch.address + patch.expected_size});
        }
        std::ranges::sort(tls_ranges, {}, &Range::begin);

        std::size_t tls_index = 0;
        for (const auto& cf : control_flow) {
            const std::uint64_t cf_end = cf.address + cf.instruction_size;
            while (tls_index < tls_ranges.size() && tls_ranges[tls_index].end <= cf.address)
                ++tls_index;
            if (tls_index < tls_ranges.size() && tls_ranges[tls_index].begin < cf_end)
                throw std::runtime_error(
                    "Prepared control-flow site overlaps a prepared TLS patch");
        }
    }

    template <class Traits>
    static PackedTlsPlan ParseFormat(
        std::span<const char> plan,
        std::span<const char> original,
        std::optional<std::span<const char>> translated_syscall_image,
        std::chrono::steady_clock::duration* hash_time) {
        if (plan.size() < Traits::kHeaderSize)
            throw std::runtime_error("Invalid packed guest TLS header");

        const auto record_count = ReadLittleEndian<std::uint32_t>(plan, 8);
        const auto syscall_count = ReadLittleEndian<std::uint32_t>(plan, 12);
        std::uint32_t control_flow_count = 0;
        if constexpr (Traits::kHasControlFlow) {
            control_flow_count = ReadLittleEndian<std::uint32_t>(plan, 16);
            const auto reserved = ReadLittleEndian<std::uint32_t>(plan, 20);
            if (reserved != 0)
                throw std::runtime_error("Invalid reserved field in WATLS006-WATLS007 header");
            if (control_flow_count > Traits::kMaxControlFlowRecords)
                throw std::runtime_error("Invalid packed guest control-flow record count");
        }
        if (record_count > Traits::kMaxRecords || syscall_count > Traits::kMaxRecords)
            throw std::runtime_error("Invalid packed guest TLS record counts");

        const auto payload = plan.subspan(Traits::kHeaderSize);
        if (record_count > payload.size() / Traits::kTlsRecordSize)
            throw std::runtime_error("Invalid packed guest TLS payload size");
        const std::size_t records_size =
            static_cast<std::size_t>(record_count) * Traits::kTlsRecordSize;
        const std::size_t after_records = payload.size() - records_size;
        if (syscall_count > after_records / sizeof(std::uint64_t))
            throw std::runtime_error("Invalid packed guest TLS payload size");
        const std::size_t syscalls_size =
            static_cast<std::size_t>(syscall_count) * sizeof(std::uint64_t);
        const std::size_t after_syscalls = after_records - syscalls_size;

        std::size_t control_flow_size = 0;
        if constexpr (Traits::kHasControlFlow) {
            if (control_flow_count > after_syscalls / Traits::kControlFlowRecordSize)
                throw std::runtime_error("Invalid packed guest control-flow payload size");
            control_flow_size =
                static_cast<std::size_t>(control_flow_count) * Traits::kControlFlowRecordSize;
        }
        if (control_flow_size != after_syscalls)
            throw std::runtime_error("Invalid packed guest TLS payload size");

        std::uint32_t policy_version = 0;
        std::uint32_t coverage_flags = 0;
        if constexpr (Traits::kHasAdmission) {
            policy_version = ReadLittleEndian<std::uint32_t>(plan, 120);
            coverage_flags = ReadLittleEndian<std::uint32_t>(plan, 124);
            if (policy_version != kGuestExecutionAdmissionPolicyVersion ||
                coverage_flags != kGuestExecutionCoverageVerified)
                throw PlanValidationError(GuestPlanValidationStatus::unsupported_policy,
                    "Packed guest TLS plan lacks the required WUGE executable-coverage attestation");
        }

        const auto hash_started = std::chrono::steady_clock::now();
        const auto source_digest = ComputeSha256(original);
        const auto payload_digest = ComputeSha256(payload);
        Digest translated_digest{};
        if (translated_syscall_image)
            translated_digest = ComputeSha256(*translated_syscall_image);
        if (hash_time)
            *hash_time += std::chrono::steady_clock::now() - hash_started;

        if (!DigestMatches(plan, Traits::kSourceDigestOffset, source_digest))
            throw PlanValidationError(GuestPlanValidationStatus::stale_source,
                "Packed guest TLS plan does not match the supplied source image");
        if (!DigestMatches(plan, Traits::kPayloadDigestOffset, payload_digest))
            throw std::runtime_error("Packed guest TLS payload digest mismatch");

        if (!translated_syscall_image) {
            if (!DigestMatches(plan, Traits::kTranslatedDigestOffset, source_digest))
                throw PlanValidationError(GuestPlanValidationStatus::stale_source,
                    "Packed AOT plan does not bind the expected unmodified image");
        } else if (translated_syscall_image->size() != original.size() ||
                   !DigestMatches(plan, Traits::kTranslatedDigestOffset, translated_digest)) {
            throw PlanValidationError(GuestPlanValidationStatus::stale_source,
                "Packed AOT plan does not match the supplied translated image");
        }

        PackedTlsPlan result;
        result.format_version = Traits::kVersion;
        result.patches = ReadTlsRecords(
            payload.first(records_size), record_count, Traits::kTlsRecordSize);
        result.syscall_sites.reserve(syscall_count);
        for (std::size_t index = 0; index < syscall_count; ++index) {
            result.syscall_sites.push_back(
                ReadLittleEndian<std::uint64_t>(
                    payload, records_size + index * sizeof(std::uint64_t)));
        }
        if constexpr (Traits::kHasControlFlow) {
            result.control_flow_sites = ReadControlFlowRecords(
                payload.subspan(records_size + syscalls_size, control_flow_size),
                control_flow_count);
            ValidateNoOverlap(result.patches, result.control_flow_sites);
        }
        for (const auto& patch : result.patches)
            (patch.fs ? result.fs_sites : result.gs_sites).push_back(patch.address);

        // Publish validation provenance only after all hashes, record layouts,
        // record bounds, and cross-record overlap checks have succeeded.
        result.validation.status = GuestPlanValidationStatus::valid;
        result.validation.format_version = Traits::kVersion;
        result.validation.source_sha256 = source_digest;
        result.validation.translated_sha256 = translated_syscall_image
            ? translated_digest : source_digest;
        result.validation.payload_sha256 = payload_digest;
        result.validation.policy_version = policy_version;
        result.validation.coverage_flags = coverage_flags;
        return result;
    }
};

} // namespace

PackedTlsPlanParseResult TryParsePackedTlsPlan(
    std::span<const char> plan,
    std::span<const char> original,
    std::optional<std::span<const char>> translated_syscall_image,
    std::chrono::steady_clock::duration* hash_time) {
    PackedTlsPlanParseResult result{};
    try {
        result.plan = TlsPlanParser::Parse(
            plan, original, translated_syscall_image, hash_time);
        result.validation = result.plan->validation;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const PlanValidationError& error) {
        result.validation.status = error.status();
        result.diagnostic = error.what();
    } catch (const std::exception& error) {
        result.validation.status = GuestPlanValidationStatus::invalid;
        result.diagnostic = error.what();
    }
    return result;
}

PackedTlsPlan ParsePackedTlsPlan(
    std::span<const char> plan,
    std::span<const char> original,
    std::optional<std::span<const char>> translated_syscall_image,
    std::chrono::steady_clock::duration* hash_time) {
    auto result = TryParsePackedTlsPlan(
        plan, original, translated_syscall_image, hash_time);
    if (!result.IsValid()) {
        throw std::runtime_error(result.diagnostic.empty()
            ? "Packed guest TLS validation failed" : result.diagnostic);
    }
    return std::move(*result.plan);
}

} // namespace winand::runtime
