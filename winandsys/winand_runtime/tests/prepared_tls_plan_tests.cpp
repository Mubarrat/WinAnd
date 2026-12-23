#include "prepared_tls_plan.h"

#include <Windows.h>
#include <bcrypt.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <source_location>
#include <span>
#include <stdexcept>
#include <vector>

namespace {

void require(bool condition, std::source_location location = std::source_location::current()) {
    if (!condition) {
        std::fprintf(stderr, "%s:%u: check failed\n", location.file_name(), location.line());
        std::_Exit(1);
    }
}

void require_message(bool condition, const char* message,
                     std::source_location location = std::source_location::current()) {
    if (!condition) {
        std::fprintf(stderr, "%s:%u: %s\n", location.file_name(), location.line(), message);
        std::_Exit(1);
    }
}

template <typename F>
void require_rejected(F&& operation) {
    try {
        operation();
    } catch (const std::runtime_error&) {
        return;
    }
    std::_Exit(1);
}

std::array<unsigned char, 32> digest(std::span<const char> bytes) {
    std::array<unsigned char, 32> result{};
    require(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                       reinterpret_cast<unsigned char*>(const_cast<char*>(bytes.data())),
                       static_cast<ULONG>(bytes.size()), result.data(),
                       static_cast<ULONG>(result.size())) >= 0);
    return result;
}

void write_u32(std::span<char> bytes, size_t offset, uint32_t value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

void write_u64(std::span<char> bytes, size_t offset, uint64_t value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

void put_hash(std::span<char> bytes, size_t offset, std::span<const char> image) {
    const auto value = digest(image);
    std::memcpy(bytes.data() + offset, value.data(), value.size());
}

template <size_t RecordSize>
struct Fixture {
    std::array<char, 8> original{char(0x64), char(0x48), char(0x8b), char(0x04),
                                 char(0x25), char(0x58), 0, 0};
    std::array<char, 8> translated{char(0x65), char(0x48), char(0x8b), char(0x04),
                                   char(0x25), char(0x58), 0x15, 0};
    std::array<char, 8> syscalls{char(0x0f), char(0x05), char(0xc3), char(0x90),
                                 char(0x90), char(0x90), char(0x90), char(0x90)};
    std::array<char, 112 + RecordSize + 8> plan{};

    Fixture() {
        std::memcpy(plan.data(), RecordSize == 309 ? "WATLS005" : "WATLS002", 8);
        write_u32(plan, 8, 1);
        write_u32(plan, 12, 1);
        put_hash(plan, 16, original);
        put_hash(plan, 48, translated);
        put_hash(plan, 80, std::span<const char>(plan).subspan(112));
        auto record = std::span<char>(plan).subspan(112, RecordSize);
        write_u64(record, 0, 0x1000);
        write_u64(record, 8, 0x2000);
        record[16] = 1;
        record[17] = 6;
        record[18] = 32;
        // WATLS005 records bind the documented API helper address.
        record[19] = 0;
        record[20] = 0;
        std::memcpy(record.data() + 21, original.data(), original.size());
        std::memcpy(record.data() + 36, translated.data(), translated.size());
        std::fill(record.begin() + 51, record.begin() + 83, char(0x90));
        if constexpr (RecordSize == 309) {
            record[307] = 16;
            record[308] = 1;
            std::fill(record.begin() + 51 + 16, record.begin() + 51 + 16 + 8, 0);
        }
        write_u64(plan, 112 + RecordSize, 0x3000);
        put_hash(plan, 80, std::span<const char>(plan).subspan(112));
    }
};

void parses_api_plan_and_binds_translated_syscall_image() {
    Fixture<309> fixture;
    const auto parsed = winand::runtime::ParsePackedTlsPlan(
        fixture.plan, fixture.original, fixture.translated);
    require(parsed.patches.size() == 1 && parsed.patches[0].api_lookup);
    require(parsed.patches[0].helper_offset == 16 && parsed.patches[0].fs);
    require(parsed.fs_sites == std::vector<uint64_t>{0x1000});
    require(parsed.gs_sites.empty());
    require(parsed.syscall_sites == std::vector<uint64_t>{0x3000});
    require(parsed.validation.IsValid());
    require(parsed.validation.status ==
            winand::runtime::GuestPlanValidationStatus::valid);
    require(parsed.validation.format_version == 5);
    require(parsed.validation.source_sha256 == digest(fixture.original));
    require(parsed.validation.translated_sha256 == digest(fixture.translated));
    require(parsed.validation.payload_sha256 == digest(
        std::span<const char>(fixture.plan).subspan(
            winand::runtime::Watls005Traits::kHeaderSize)));
}

void validated_empty_plan_is_distinct_from_an_unvalidated_default() {
    using namespace winand::runtime;

    const PackedTlsPlan unvalidated{};
    require(!unvalidated.validation.IsValid());
    require(unvalidated.validation.status == GuestPlanValidationStatus::not_validated);

    std::array<char, Watls005Traits::kHeaderSize> plan{};
    const std::array<char, 1> original{'x'};
    std::memcpy(plan.data(), "WATLS005", 8);
    put_hash(plan, Watls005Traits::kSourceDigestOffset, original);
    put_hash(plan, Watls005Traits::kTranslatedDigestOffset, original);
    put_hash(plan, Watls005Traits::kPayloadDigestOffset,
             std::span<const char>(plan).subspan(Watls005Traits::kHeaderSize));

    const auto parse_result = TryParsePackedTlsPlan(plan, original);
    require_message(parse_result.IsValid() && parse_result.plan.has_value() &&
            parse_result.validation.status == GuestPlanValidationStatus::valid &&
            parse_result.diagnostic.empty(),
            "validated empty plan did not produce a successful typed result");
    const auto& parsed = *parse_result.plan;
    require(parsed.patches.empty() && parsed.gs_sites.empty() &&
            parsed.fs_sites.empty() && parsed.syscall_sites.empty() &&
            parsed.control_flow_sites.empty());
    require(parsed.validation.IsValid());
    require(parsed.validation.format_version == Watls005Traits::kVersion);
    require(parsed.validation.source_sha256 == digest(original));
    require(parsed.validation.translated_sha256 == digest(original));
    require(parsed.validation.payload_sha256 == digest(
        std::span<const char>(plan).subspan(Watls005Traits::kHeaderSize)));
}

void watls007_requires_source_bound_executable_coverage_attestation() {
    using namespace winand::runtime;

    std::array<char, Watls007Traits::kHeaderSize> plan{};
    const std::array<char, 1> original{'x'};
    std::memcpy(plan.data(), "WATLS007", 8);
    put_hash(plan, Watls007Traits::kSourceDigestOffset, original);
    put_hash(plan, Watls007Traits::kTranslatedDigestOffset, original);
    put_hash(plan, Watls007Traits::kPayloadDigestOffset,
             std::span<const char>(plan).subspan(Watls007Traits::kHeaderSize));
    const auto write_u32 = [&](std::size_t offset, std::uint32_t value) {
        std::memcpy(plan.data() + offset, &value, sizeof(value));
    };
    write_u32(120, kGuestExecutionAdmissionPolicyVersion);
    write_u32(124, kGuestExecutionCoverageVerified);

    const auto valid = TryParsePackedTlsPlan(plan, original);
    require(valid.IsValid() && valid.validation.IsExecutionAdmissible());
    require(valid.validation.format_version == Watls007Traits::kVersion);
    require(valid.validation.policy_version == kGuestExecutionAdmissionPolicyVersion);
    require(valid.validation.coverage_flags == kGuestExecutionCoverageVerified);
    require(IsValidPreparedControlFlowKind(
        static_cast<std::uint8_t>(PreparedControlFlowKind::direct_jump)));
    require(IsValidPreparedControlFlowKind(
        static_cast<std::uint8_t>(PreparedControlFlowKind::conditional_branch)));
    require(IsValidPreparedControlFlowKind(
        static_cast<std::uint8_t>(PreparedControlFlowKind::loop_branch)));
    require(!IsValidPreparedControlFlowKind(7));

    auto missing_coverage = plan;
    const std::uint32_t no_coverage = 0;
    std::memcpy(missing_coverage.data() + 124, &no_coverage, sizeof(no_coverage));
    const auto rejected_coverage = TryParsePackedTlsPlan(missing_coverage, original);
    require(!rejected_coverage.IsValid() &&
            rejected_coverage.validation.status == GuestPlanValidationStatus::unsupported_policy);

    auto unsupported_policy = plan;
    const std::uint32_t next_policy = kGuestExecutionAdmissionPolicyVersion + 1;
    std::memcpy(unsupported_policy.data() + 120, &next_policy, sizeof(next_policy));
    const auto rejected_policy = TryParsePackedTlsPlan(unsupported_policy, original);
    require(!rejected_policy.IsValid() &&
            rejected_policy.validation.status == GuestPlanValidationStatus::unsupported_policy);
}

void parse_result_reports_failure_provenance_without_a_plan() {
    using namespace winand::runtime;

    Fixture<309> fixture;
    auto stale_source = fixture.original;
    stale_source[0] ^= 1;
    auto stale = TryParsePackedTlsPlan(
        fixture.plan, stale_source, fixture.translated);
    require_message(!stale.IsValid() && !stale.plan &&
            stale.validation.status == GuestPlanValidationStatus::stale_source &&
            !stale.diagnostic.empty(),
            "stale source bytes did not produce an explicit stale-source result");

    auto malformed = fixture.plan;
    malformed[112 + 308] = 0x80;
    put_hash(malformed, 80, std::span<const char>(malformed).subspan(112));
    auto invalid = TryParsePackedTlsPlan(
        malformed, fixture.original, fixture.translated);
    require_message(!invalid.IsValid() && !invalid.plan &&
            invalid.validation.status == GuestPlanValidationStatus::invalid &&
            !invalid.diagnostic.empty(),
            "malformed records did not produce an explicit invalid result");

    auto unsupported = fixture.plan;
    std::memcpy(unsupported.data(), "WATLS008", 8);
    auto policy = TryParsePackedTlsPlan(
        unsupported, fixture.original, fixture.translated);
    require_message(!policy.IsValid() && !policy.plan &&
            policy.validation.status == GuestPlanValidationStatus::unsupported_policy &&
            !policy.diagnostic.empty(),
            "unsupported plan version did not produce an explicit policy result");
}

void parses_segment_base_api_flag() {
    Fixture<309> fixture;
    fixture.plan[112 + 308] = 0x03;
    put_hash(fixture.plan, 80, std::span<const char>(fixture.plan).subspan(112));
    const auto parsed = winand::runtime::ParsePackedTlsPlan(
        fixture.plan, fixture.original, fixture.translated);
    require(parsed.patches.size() == 1 && parsed.patches[0].api_lookup &&
            parsed.patches[0].segment_base && parsed.patches[0].fs);
}

void rejects_legacy_tls_record_without_api_lookup() {
    Fixture<115> fixture;
    require_rejected([&] {
        (void)winand::runtime::ParsePackedTlsPlan(
            fixture.plan, fixture.original, fixture.translated);
    });
}

void rejects_pre_policy_watls004_plan() {
    Fixture<309> fixture;
    std::memcpy(fixture.plan.data(), "WATLS004", 8);
    require_rejected([&] {
        (void)winand::runtime::ParsePackedTlsPlan(
            fixture.plan, fixture.original, fixture.translated);
    });
}

void rejects_records_without_api_lookup() {
    Fixture<309> fixture;
    fixture.plan[112 + 307] = 0;
    fixture.plan[112 + 308] = 0;
    put_hash(fixture.plan, 80, std::span<const char>(fixture.plan).subspan(112));
    require_rejected([&] {
        (void)winand::runtime::ParsePackedTlsPlan(
            fixture.plan, fixture.original, fixture.translated);
    });
}

void rejects_stale_hashes_truncated_payload_and_malformed_lookup_records() {
    Fixture<309> fixture;
    auto stale_source = fixture.plan;
    stale_source[16] ^= 1;
    require_rejected([&] {
        (void)winand::runtime::ParsePackedTlsPlan(stale_source, fixture.original,
                                                   fixture.translated);
    });

    auto wrong_image = fixture.translated;
    wrong_image[0] ^= 1;
    require_rejected([&] {
        (void)winand::runtime::ParsePackedTlsPlan(fixture.plan, fixture.original,
                                                   wrong_image);
    });

    const auto truncated = std::span<const char>(fixture.plan).first(fixture.plan.size() - 1);
    require_rejected([&] {
        (void)winand::runtime::ParsePackedTlsPlan(truncated, fixture.original,
                                                   fixture.translated);
    });

    auto invalid_flags = fixture.plan;
    invalid_flags[112 + 308] = 0x80;
    put_hash(invalid_flags, 80, std::span<const char>(invalid_flags).subspan(112));
    require_rejected([&] {
        (void)winand::runtime::ParsePackedTlsPlan(invalid_flags, fixture.original,
                                                   fixture.translated);
    });

    auto invalid_helper_offset = fixture.plan;
    invalid_helper_offset[112 + 307] = static_cast<char>(0xfa);
    put_hash(invalid_helper_offset, 80, std::span<const char>(invalid_helper_offset).subspan(112));
    require_rejected([&] {
        (void)winand::runtime::ParsePackedTlsPlan(invalid_helper_offset, fixture.original,
                                                   fixture.translated);
    });
}

void rejects_missing_or_unexpected_translated_syscall_images() {
    Fixture<309> fixture;
    require_rejected([&] {
        (void)winand::runtime::ParsePackedTlsPlan(fixture.plan, fixture.original);
    });
    auto empty_translation = fixture.plan;
    put_hash(empty_translation, 48, fixture.original);
    require_rejected([&] {
        (void)winand::runtime::ParsePackedTlsPlan(
            empty_translation, fixture.original, fixture.translated);
    });

    auto empty_file_plan = fixture.plan;
    put_hash(empty_file_plan, 48, fixture.original);
    require_rejected([&] {
        (void)winand::runtime::ParsePackedTlsPlan(
            empty_file_plan, fixture.original, std::span<const char>{});
    });
}

struct Watls006Fixture {
    std::array<char, 8> original{char(0x64), char(0x48), char(0x8b), char(0x04),
                                 char(0x25), char(0x58), 0, 0};
    std::array<char, 8> translated{char(0x65), char(0x48), char(0x8b), char(0x04),
                                   char(0x25), char(0x58), 0x15, 0};
    std::vector<char> plan;

    explicit Watls006Fixture(
        std::vector<winand::runtime::PreparedControlFlowRecord> cf_records) {
        constexpr std::size_t kHeader = winand::runtime::Watls006Traits::kHeaderSize;
        constexpr std::size_t kTls = winand::runtime::Watls006Traits::kTlsRecordSize;
        constexpr std::size_t kCf = winand::runtime::Watls006Traits::kControlFlowRecordSize;
        plan.assign(kHeader + kTls + 8 + cf_records.size() * kCf, 0);
        std::memcpy(plan.data(), "WATLS006", 8);
        write_u32(plan, 8, 1);
        write_u32(plan, 12, 1);
        write_u32(plan, 16, static_cast<uint32_t>(cf_records.size()));
        write_u32(plan, 20, 0);
        put_hash(plan, 24, original);
        put_hash(plan, 56, translated);

        auto record = std::span<char>(plan).subspan(kHeader, kTls);
        write_u64(record, 0, 0x1000);
        write_u64(record, 8, 0x2000);
        record[16] = 1;
        record[17] = 6;
        record[18] = 32;
        record[19] = 0;
        record[20] = 0;
        std::memcpy(record.data() + 21, original.data(), original.size());
        std::memcpy(record.data() + 36, translated.data(), translated.size());
        std::fill(record.begin() + 51, record.begin() + 83, char(0x90));
        record[307] = 16;
        record[308] = 1;
        std::fill(record.begin() + 51 + 16, record.begin() + 51 + 16 + 8, 0);
        write_u64(plan, kHeader + kTls, 0x3000);

        for (std::size_t i = 0; i < cf_records.size(); ++i) {
            std::memcpy(plan.data() + kHeader + kTls + 8 + i * kCf,
                        &cf_records[i], kCf);
        }
        RehashPayload();
    }

    void RehashPayload() {
        constexpr std::size_t kHeader = winand::runtime::Watls006Traits::kHeaderSize;
        put_hash(plan, 88, std::span<const char>(plan).subspan(kHeader));
    }
};

winand::runtime::PreparedControlFlowRecord MakeGsIndirectCall(uint64_t address) {
    winand::runtime::PreparedControlFlowRecord record{};
    record.address = address;
    record.kind = static_cast<uint8_t>(winand::runtime::PreparedControlFlowKind::call);
    record.instruction_size = 9;
    record.flags = winand::runtime::PreparedControlFlowSite::kGsOverrideFlag;
    // call qword ptr gs:[0x1d8]
    record.original = {0x65, 0xff, 0x14, 0x25, 0xd8, 0x01, 0x00, 0x00, 0x00};
    return record;
}

void parses_watls006_with_gs_indirect_call() {
    Watls006Fixture fixture({MakeGsIndirectCall(0x4000)});
    const auto parsed = winand::runtime::ParsePackedTlsPlan(
        fixture.plan, fixture.original, fixture.translated);
    require(parsed.format_version == 6);
    require(parsed.patches.size() == 1);
    require(parsed.syscall_sites == std::vector<uint64_t>{0x3000});
    require(parsed.control_flow_sites.size() == 1);
    const auto& cf = parsed.control_flow_sites[0];
    require(cf.address == 0x4000);
    require(cf.kind == winand::runtime::PreparedControlFlowKind::call);
    require(cf.instruction_size == 9);
    require(cf.has_gs_override() && !cf.has_fs_override());
    require(parsed.validation.IsValid());
    require(parsed.validation.format_version == 6);
    require(parsed.validation.source_sha256 == digest(fixture.original));
    require(parsed.validation.translated_sha256 == digest(fixture.translated));
    require(parsed.validation.payload_sha256 == digest(
        std::span<const char>(fixture.plan).subspan(
            winand::runtime::Watls006Traits::kHeaderSize)));
}

void rejects_malformed_watls006_control_flow_records() {
    {
        Watls006Fixture fixture({MakeGsIndirectCall(0x4000)});
        write_u32(fixture.plan, 20, 1); // non-zero reserved header field
        require_rejected([&] {
            (void)winand::runtime::ParsePackedTlsPlan(
                fixture.plan, fixture.original, fixture.translated);
        });
    }
    {
        auto bad = MakeGsIndirectCall(0x4000);
        bad.kind = 0;
        Watls006Fixture fixture({bad});
        require_rejected([&] {
            (void)winand::runtime::ParsePackedTlsPlan(
                fixture.plan, fixture.original, fixture.translated);
        });
    }
    {
        auto bad = MakeGsIndirectCall(0x4000);
        bad.instruction_size = 16;
        Watls006Fixture fixture({bad});
        require_rejected([&] {
            (void)winand::runtime::ParsePackedTlsPlan(
                fixture.plan, fixture.original, fixture.translated);
        });
    }
    {
        auto bad = MakeGsIndirectCall(0x4000);
        bad.flags = winand::runtime::PreparedControlFlowSite::kAllowedFlagsMask;
        Watls006Fixture fixture({bad});
        require_rejected([&] {
            (void)winand::runtime::ParsePackedTlsPlan(
                fixture.plan, fixture.original, fixture.translated);
        });
    }
    {
        auto bad = MakeGsIndirectCall(0x4000);
        bad.reserved[2] = 1;
        Watls006Fixture fixture({bad});
        require_rejected([&] {
            (void)winand::runtime::ParsePackedTlsPlan(
                fixture.plan, fixture.original, fixture.translated);
        });
    }
    {
        auto bad = MakeGsIndirectCall(0x4000);
        bad.padding = 1;
        Watls006Fixture fixture({bad});
        require_rejected([&] {
            (void)winand::runtime::ParsePackedTlsPlan(
                fixture.plan, fixture.original, fixture.translated);
        });
    }
    {
        auto bad = MakeGsIndirectCall(0x4000);
        bad.original[14] = 0x90; // non-zero trailing byte past instruction_size
        Watls006Fixture fixture({bad});
        require_rejected([&] {
            (void)winand::runtime::ParsePackedTlsPlan(
                fixture.plan, fixture.original, fixture.translated);
        });
    }
    {
        Watls006Fixture fixture({MakeGsIndirectCall(0x4000), MakeGsIndirectCall(0x4005)});
        require_rejected([&] {
            (void)winand::runtime::ParsePackedTlsPlan(
                fixture.plan, fixture.original, fixture.translated);
        });
    }
    {
        Watls006Fixture fixture({MakeGsIndirectCall(0x1002)}); // overlaps TLS patch [0x1000, 0x1006)
        require_rejected([&] {
            (void)winand::runtime::ParsePackedTlsPlan(
                fixture.plan, fixture.original, fixture.translated);
        });
    }
    {
        Watls006Fixture fixture({MakeGsIndirectCall(0x4000)});
        const auto truncated = std::span<const char>(fixture.plan).first(fixture.plan.size() - 1);
        require_rejected([&] {
            (void)winand::runtime::ParsePackedTlsPlan(
                truncated, fixture.original, fixture.translated);
        });
    }
}

} // namespace

int main() {
    try {
        parses_api_plan_and_binds_translated_syscall_image();
        validated_empty_plan_is_distinct_from_an_unvalidated_default();
        watls007_requires_source_bound_executable_coverage_attestation();
        parse_result_reports_failure_provenance_without_a_plan();
        parses_segment_base_api_flag();
        rejects_legacy_tls_record_without_api_lookup();
        rejects_pre_policy_watls004_plan();
        rejects_records_without_api_lookup();
        rejects_stale_hashes_truncated_payload_and_malformed_lookup_records();
        rejects_missing_or_unexpected_translated_syscall_images();
        parses_watls006_with_gs_indirect_call();
        rejects_malformed_watls006_control_flow_records();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "unexpected parser exception: %s\n", error.what());
        return 2;
    }
}
