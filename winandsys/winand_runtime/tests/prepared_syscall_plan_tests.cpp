#include "prepared_syscall_plan.h"

#include <Windows.h>
#include <bcrypt.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <source_location>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, std::source_location location = std::source_location::current()) {
    if (!condition) {
        std::fprintf(stderr, "%s:%u: check failed\n", location.file_name(), location.line());
        std::_Exit(1);
    }
}

void require_rejected(auto&& operation) {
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

struct Fixture {
    std::array<char, 8> original{char(0xb8), 39, 0, 0, 0, char(0x0f), char(0x05), char(0xc3)};
    std::array<char, 8> translated{char(0xb8), 39, 0, 0, 0, char(0x0f), char(0x0b), char(0xc3)};
    std::array<char, 144> plan{};

    Fixture() {
        std::memcpy(plan.data(), "WASYSP03", 8);
        write_u32(plan, 8, 3);
        write_u32(plan, 12, 2);
        write_u32(plan, 16, 0);
        write_u32(plan, 20, 1);
        put_hash(plan, 24, original);
        put_hash(plan, 88, translated);
        write_u64(plan, 120, 0x1000);
        write_u64(plan, 128, 0);
        write_u32(plan, 136, 39);
        plan[140] = 1;
        plan[141] = 7;
    }
};

void parses_real_fused_syscall_plan_and_binds_it_to_both_images() {
    Fixture fixture;
    require_rejected([&] {
        (void)winand::runtime::ParsePreparedSyscallPlan(
            fixture.plan, fixture.original, std::nullopt);
    });
    const auto parsed = winand::runtime::ParsePreparedSyscallPlan(
        fixture.plan, fixture.original, std::span<const char>(fixture.translated));
    require(parsed.encoding == winand::elf::Image::SyscallEncoding::prepared);
    require(parsed.sites.empty() && parsed.fused_sites.size() == 1);
    require(parsed.fused_sites[0].address == 0x1000 && parsed.fused_sites[0].number == 39);
}

void rejects_plan_source_image_and_record_corruption() {
    Fixture fixture;
    auto bad_source_hash = fixture.plan;
    bad_source_hash[24] ^= 1;
    require_rejected([&] {
        (void)winand::runtime::ParsePreparedSyscallPlan(
            bad_source_hash, fixture.original, std::span<const char>(fixture.translated));
    });

    constexpr std::array<const char*, 2> obsolete_magics{
        "WASYSP01", "WASYSP02"};
    for (const char* obsolete_magic : obsolete_magics) {
        auto obsolete_plan = fixture.plan;
        std::memcpy(obsolete_plan.data(), obsolete_magic, 8);
        require_rejected([&] {
            (void)winand::runtime::ParsePreparedSyscallPlan(
                obsolete_plan, fixture.original, std::span<const char>(fixture.translated));
        });
    }

    auto bad_translated = fixture.translated;
    bad_translated[7] ^= 1;
    require_rejected([&] {
        (void)winand::runtime::ParsePreparedSyscallPlan(
            fixture.plan, fixture.original, std::span<const char>(bad_translated));
    });

    auto changed_outside_record = fixture.translated;
    changed_outside_record[7] ^= 1;
    auto rehashed_plan = fixture.plan;
    put_hash(rehashed_plan, 88, changed_outside_record);
    require_rejected([&] {
        (void)winand::runtime::ParsePreparedSyscallPlan(
            rehashed_plan, fixture.original, std::span<const char>(changed_outside_record));
    });

    auto truncated = std::span<const char>(fixture.plan).first(fixture.plan.size() - 1);
    require_rejected([&] {
        (void)winand::runtime::ParsePreparedSyscallPlan(
            truncated, fixture.original, std::span<const char>(fixture.translated));
    });

    auto invalid_record = fixture.plan;
    invalid_record[141] = 2;
    require_rejected([&] {
        (void)winand::runtime::ParsePreparedSyscallPlan(
            invalid_record, fixture.original, std::span<const char>(fixture.translated));
    });

    const std::array<uint64_t, 1> wrong_expected_site{0x1001};
    require_rejected([&] {
        (void)winand::runtime::ParsePreparedSyscallPlan(
            fixture.plan, fixture.original, std::span<const char>(fixture.translated),
            wrong_expected_site);
    });
}

void accepts_empty_plan_only_when_no_image_change_is_claimed() {
    std::array<char, 120> plan{};
    constexpr std::array<char, 8> original{
        char(0x90), char(0xc3), char(0x90), char(0x90),
        char(0x90), char(0x90), char(0x90), char(0x90)};
    std::memcpy(plan.data(), "WASYSP03", 8);
    write_u32(plan, 8, 3);
    write_u32(plan, 12, 2);
    put_hash(plan, 24, original);
    put_hash(plan, 88, original);
    const auto parsed = winand::runtime::ParsePreparedSyscallPlan(plan, original, std::nullopt);
    require(parsed.encoding == winand::elf::Image::SyscallEncoding::prepared);
    require(parsed.sites.empty() && parsed.fused_sites.empty());

    // Artifact transport may retain a byte-identical executable sidecar even
    // when no syscall instruction needed rewriting. Its presence is harmless
    // only when both the bytes and committed digest are exactly the source.
    const auto identical = winand::runtime::ParsePreparedSyscallPlan(
        plan, original, std::span<const char>(original));
    require(identical.sites.empty() && identical.fused_sites.empty());

    const std::array<uint64_t, 1> unexpected_site{0x1000};
    require_rejected([&] {
        (void)winand::runtime::ParsePreparedSyscallPlan(
            plan, original, std::nullopt, unexpected_site);
    });

    auto changed = original;
    changed[0] ^= 1;
    require_rejected([&] {
        (void)winand::runtime::ParsePreparedSyscallPlan(
            plan, original, std::span<const char>(changed));
    });
}

void syscall_coverage_validates_records_without_scanning_embedded_data_bytes() {
    std::array<char, 0x10a> elf{};
    elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
    elf[4] = 2; elf[5] = 1;
    write_u64(elf, 32, 64);
    const std::array<uint16_t, 3> elf_sizes{56, 1, 0};
    std::memcpy(elf.data() + 54, elf_sizes.data(), sizeof(elf_sizes));
    write_u32(elf, 64, 1); // PT_LOAD
    write_u32(elf, 68, 5); // PF_R | PF_X
    write_u64(elf, 72, 0x100);
    write_u64(elf, 80, 0x1000);
    write_u64(elf, 96, 10);
    write_u64(elf, 104, 10);
    constexpr std::array<char, 8> code{
        char(0xb8), 39, 0, 0, 0, char(0x0f), char(0x05), char(0xc3)};
    std::copy(code.begin(), code.end(), elf.begin() + 0x100);

    constexpr std::array<uint64_t, 1> standalone_site{0x1005};
    winand::runtime::ValidatePreparedSyscallRecords(elf, standalone_site, {});
    const winand::elf::Image::FusedSyscallSite fused_site{0x1000, 39};
    winand::runtime::ValidatePreparedSyscallRecords(
        elf, {}, std::span(&fused_site, 1));
    // A raw 0f 05 byte sequence in executable-segment data is not an
    // instruction and must not be mistaken for an uncovered syscall.
    elf[0x108] = char(0x0f);
    elf[0x109] = char(0x05);
    winand::runtime::ValidatePreparedSyscallRecords(elf, {}, {});
    constexpr std::array<uint64_t, 2> duplicate_sites{0x1005, 0x1006};
    require_rejected([&] {
        winand::runtime::ValidatePreparedSyscallRecords(elf, duplicate_sites, {});
    });
    std::array<char, 32> malformed{};
    require_rejected([&] {
        winand::runtime::ValidatePreparedSyscallRecords(malformed, {}, {});
    });
}

} // namespace

int main() {
    try {
        parses_real_fused_syscall_plan_and_binds_it_to_both_images();
        rejects_plan_source_image_and_record_corruption();
        accepts_empty_plan_only_when_no_image_change_is_claimed();
        syscall_coverage_validates_records_without_scanning_embedded_data_bytes();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "unexpected parser exception: %s\n", error.what());
        return 2;
    }
}
