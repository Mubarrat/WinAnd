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
    invalid_helper_offset[112 + 307] = 250;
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

} // namespace

int main() {
    try {
        parses_api_plan_and_binds_translated_syscall_image();
        parses_segment_base_api_flag();
        rejects_legacy_tls_record_without_api_lookup();
        rejects_pre_policy_watls004_plan();
        rejects_records_without_api_lookup();
        rejects_stale_hashes_truncated_payload_and_malformed_lookup_records();
        rejects_missing_or_unexpected_translated_syscall_images();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "unexpected parser exception: %s\n", error.what());
        return 2;
    }
}
