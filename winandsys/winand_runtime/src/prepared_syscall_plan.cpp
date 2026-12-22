#include "prepared_syscall_plan.h"
#include "winand/guest_syscall_instruction.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <bcrypt.h>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

namespace winand::runtime {
namespace {

constexpr size_t kHeaderSize = 120;
constexpr size_t kRecordSize = 24;
constexpr uint32_t kMaximumRecordCount = 1'000'000;
constexpr uint32_t kCoverageVerified = 1u << 1;

uint32_t read_u32(std::span<const char> bytes, size_t offset) {
    uint32_t value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

uint64_t read_u64(std::span<const char> bytes, size_t offset) {
    uint64_t value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

std::array<unsigned char, 32> sha256(std::span<const char> bytes) {
    if (bytes.size() > std::numeric_limits<ULONG>::max())
        throw std::runtime_error("Prepared syscall image exceeds the hash size limit");
    std::array<unsigned char, 32> digest{};
    const auto status = BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
        reinterpret_cast<unsigned char*>(const_cast<char*>(bytes.data())),
        static_cast<ULONG>(bytes.size()), digest.data(), static_cast<ULONG>(digest.size()));
    if (status < 0) throw std::runtime_error("Cannot hash prepared syscall image");
    return digest;
}

bool digest_matches(std::span<const char> plan, size_t offset,
                    const std::array<unsigned char, 32>& digest) {
    return std::memcmp(plan.data() + offset, digest.data(), digest.size()) == 0;
}

uint64_t read_elf_field(std::span<const char> image, size_t offset, size_t width) {
    if (offset > image.size() || width > image.size() - offset || width > 8)
        throw std::runtime_error("Truncated ELF program header in syscall coverage scan");
    uint64_t value = 0;
    for (size_t index = 0; index < width; ++index)
        value |= static_cast<uint64_t>(static_cast<unsigned char>(image[offset + index])) <<
                 (index * 8);
    return value;
}

} // namespace

void ValidatePreparedSyscallRecords(
    std::span<const char> original, std::span<const uint64_t> sites,
    std::span<const winand::elf::Image::FusedSyscallSite> fused) {
    const auto program_header_offset = read_elf_field(original, 32, 8);
    const auto entry_size = read_elf_field(original, 54, 2);
    const auto entry_count = read_elf_field(original, 56, 2);
    if (entry_size != 56 || program_header_offset > original.size() ||
        entry_count > (original.size() - program_header_offset) / entry_size)
        throw std::runtime_error("Invalid ELF program headers for syscall coverage");

    std::vector<uint64_t> expected(sites.begin(), sites.end());
    expected.reserve(expected.size() + fused.size());
    for (const auto& site : fused) {
        if (site.address > UINT64_MAX - 5)
            throw std::runtime_error("Fused guest syscall address overflow");
        expected.push_back(site.address + 5);
    }
    std::ranges::sort(expected);
    if (std::adjacent_find(expected.begin(), expected.end()) != expected.end())
        throw std::runtime_error("Duplicate prepared guest syscall address");

    const auto executable_file_offset = [&](uint64_t address, uint64_t length) {
        for (uint64_t index = 0; index < entry_count; ++index) {
            const auto header = static_cast<size_t>(program_header_offset + index * entry_size);
            if (read_elf_field(original, header, 4) != 1 ||
                !(read_elf_field(original, header + 4, 4) & 1)) continue;
            const auto file_offset = read_elf_field(original, header + 8, 8);
            const auto virtual_address = read_elf_field(original, header + 16, 8);
            const auto file_size = read_elf_field(original, header + 32, 8);
            if (address < virtual_address) continue;
            const auto relative = address - virtual_address;
            if (relative <= file_size && length <= file_size - relative &&
                file_offset <= original.size() && relative <= original.size() - file_offset &&
                length <= original.size() - file_offset - relative)
                return file_offset + relative;
        }
        throw std::runtime_error("Prepared syscall site is outside executable ELF bytes");
    };

    // Completeness comes from the preparation-time disassembler's recorded
    // coverage bit, bound to the exact source ELF digest. Runtime validates
    // every declared site against executable bytes; scanning every byte for
    // 0f 05 here would mistake immediates and embedded literals for opcodes.
    for (const auto address : sites) {
        const auto offset = executable_file_offset(address, 2);
        if (original[static_cast<size_t>(offset)] != '\x0f' ||
            original[static_cast<size_t>(offset + 1)] != '\x05')
            throw std::runtime_error("Prepared standalone syscall record does not match executable bytes");
    }
    for (const auto& site : fused) {
        const auto offset = executable_file_offset(site.address, 7);
        if (original[static_cast<size_t>(offset)] != '\xb8' ||
            read_elf_field(original, static_cast<size_t>(offset + 1), 4) != site.number ||
            original[static_cast<size_t>(offset + 5)] != '\x0f' ||
            original[static_cast<size_t>(offset + 6)] != '\x05')
            throw std::runtime_error("Prepared fused syscall record does not match executable bytes");
    }
}

PreparedSyscallPlan ParsePreparedSyscallPlan(
    std::span<const char> plan, std::span<const char> original,
    std::optional<std::span<const char>> translated,
    std::span<const uint64_t> expected_sites) {
    if (plan.size() < kHeaderSize || std::memcmp(plan.data(),
            winand::guest::kPreparedSyscallPlanMagic.data(),
            winand::guest::kPreparedSyscallPlanMagic.size()) != 0)
        throw std::runtime_error("Invalid prepared guest syscall binary plan");

    const auto version = read_u32(plan, 8);
    const auto flags = read_u32(plan, 12);
    const auto standalone_count = read_u32(plan, 16);
    const auto fused_count = read_u32(plan, 20);
    if (version != winand::guest::kPreparedSyscallPlanVersion ||
        (flags & ~(1u | kCoverageVerified)) ||
        !(flags & kCoverageVerified) || standalone_count > kMaximumRecordCount ||
        fused_count > kMaximumRecordCount)
        throw std::runtime_error("Invalid prepared guest syscall binary plan counts");

    const size_t total_records = static_cast<size_t>(standalone_count) + fused_count;
    if (total_records > (plan.size() - kHeaderSize) / kRecordSize ||
        plan.size() != kHeaderSize + total_records * kRecordSize)
        throw std::runtime_error("Invalid prepared guest syscall binary plan counts");

    const auto original_digest = sha256(original);
    if (!digest_matches(plan, 24, original_digest))
        throw std::runtime_error("Prepared guest syscall plan does not match the original ELF");

    PreparedSyscallPlan result;
    result.source_sha256 = original_digest;
    result.executable_coverage_verified = true;
    const bool has_records = total_records != 0;
    if (!has_records) {
        if (!digest_matches(plan, 88, original_digest))
            throw std::runtime_error(
                "Empty prepared syscall plan does not bind the original executable digest");
        if (translated && (translated->size() != original.size() ||
                !std::ranges::equal(*translated, original) ||
                !digest_matches(plan, 88, sha256(*translated))))
            throw std::runtime_error(
                "Empty prepared syscall plan has a non-identical translated image");
        if (!expected_sites.empty())
            throw std::runtime_error(
                "Empty prepared syscall plan disagrees with the TLS syscall-site list");
        return result;
    }
    if (!translated)
        throw std::runtime_error(
            "Prepared syscall records require their translated executable image");
    if (translated->size() != original.size())
        throw std::runtime_error(
            "Prepared syscall executable image has a different size from its source");
    if (!digest_matches(plan, 88, sha256(*translated)))
        throw std::runtime_error(
            "Prepared syscall executable image digest does not match its binary plan");

    std::vector<std::pair<size_t, size_t>> ranges;
    ranges.reserve(total_records);
    result.sites.reserve(standalone_count);
    result.fused_sites.reserve(fused_count);
    uint64_t previous_address = 0;
    for (size_t index = 0; index < total_records; ++index) {
        const size_t record_offset = kHeaderSize + index * kRecordSize;
        const uint64_t address = read_u64(plan, record_offset);
        const uint64_t file_offset = read_u64(plan, record_offset + 8);
        const uint32_t syscall_number = read_u32(plan, record_offset + 16);
        const auto* record = reinterpret_cast<const unsigned char*>(plan.data() + record_offset);
        const uint8_t fused = record[20];
        const uint8_t record_size = record[21];
        uint16_t reserved{};
        std::memcpy(&reserved, record + 22, sizeof(reserved));
        const size_t expected_size = fused ? 7 : 2;
        if (fused > 1 || record_size != expected_size || reserved ||
            (index && address <= previous_address) || file_offset > original.size() ||
            expected_size > original.size() - static_cast<size_t>(file_offset))
            throw std::runtime_error("Invalid prepared guest syscall record");
        previous_address = address;

        const auto offset = static_cast<size_t>(file_offset);
        const auto* source = reinterpret_cast<const unsigned char*>(original.data() + offset);
        const auto* output = reinterpret_cast<const unsigned char*>(translated->data() + offset);
        const size_t instruction_offset = fused ? 5 : 0;
        if ((fused && (source[0] != 0xb8 || output[0] != 0xb8 ||
                       std::memcmp(source, output, 5) != 0 ||
                       std::memcmp(source + 1, &syscall_number, sizeof(syscall_number)) != 0)) ||
            (!fused && syscall_number != 0) || source[instruction_offset] != 0x0f ||
            source[instruction_offset + 1] != 0x05 || output[instruction_offset] != 0x0f ||
            output[instruction_offset + 1] != 0x0b)
            throw std::runtime_error("Unexpected prepared guest syscall instruction change");

        ranges.emplace_back(offset, offset + expected_size);
        if (fused)
            result.fused_sites.push_back({address, syscall_number});
        else
            result.sites.push_back(address);
    }

    if (result.sites.size() != standalone_count || result.fused_sites.size() != fused_count)
        throw std::runtime_error("Prepared guest syscall record counts disagree with the binary plan");

    std::sort(ranges.begin(), ranges.end());
    size_t previous = 0;
    for (const auto [start, end] : ranges) {
        if (start < previous ||
            std::memcmp(original.data() + previous, translated->data() + previous,
                        start - previous) != 0)
            throw std::runtime_error("Unexpected prepared guest syscall image change");
        previous = end;
    }
    if (std::memcmp(original.data() + previous, translated->data() + previous,
                    original.size() - previous) != 0)
        throw std::runtime_error("Unexpected prepared guest syscall image change");

    std::sort(result.sites.begin(), result.sites.end());
    if (!expected_sites.empty() && !std::ranges::equal(expected_sites, result.sites))
        throw std::runtime_error("Prepared guest syscall sites disagree with the translation plan");
    return result;
}

} // namespace winand::runtime
