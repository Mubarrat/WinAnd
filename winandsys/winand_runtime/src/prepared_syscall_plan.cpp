#include "prepared_syscall_plan.h"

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

} // namespace

PreparedSyscallPlan ParsePreparedSyscallPlan(
    std::span<const char> plan, std::span<const char> original,
    std::optional<std::span<const char>> translated,
    std::span<const uint64_t> expected_sites) {
    if (plan.size() < kHeaderSize || std::memcmp(plan.data(), "WASYSP01", 8) != 0)
        throw std::runtime_error("Invalid prepared guest syscall binary plan");

    const auto version = read_u32(plan, 8);
    const auto flags = read_u32(plan, 12);
    const auto standalone_count = read_u32(plan, 16);
    const auto fused_count = read_u32(plan, 20);
    if (version != 1 || (flags & ~1u) || standalone_count > kMaximumRecordCount ||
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
    const bool has_records = total_records != 0;
    if (!has_records) {
        if (translated || !digest_matches(plan, 88, original_digest))
            throw std::runtime_error("Prepared guest syscall image failed integrity verification");
        return result;
    }
    if (!translated || translated->size() != original.size() ||
        !digest_matches(plan, 88, sha256(*translated)))
        throw std::runtime_error("Prepared guest syscall image failed integrity verification");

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
