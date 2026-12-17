#include "prepared_tls_plan.h"

#include <Windows.h>
#include <bcrypt.h>

#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

namespace winand::runtime {
namespace {

constexpr size_t kHeaderSize = 112;
constexpr size_t kTlsRecordSize = 309;
constexpr size_t kMaximumRecords = 256 * 1024 * 1024 / kTlsRecordSize;

uint32_t read_u32(std::span<const char> bytes, size_t offset) {
    uint32_t value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

uint64_t read_u64_le(std::span<const char> bytes, size_t offset) {
    uint64_t value = 0;
    for (unsigned index = 0; index < 8; ++index)
        value |= uint64_t{static_cast<unsigned char>(bytes[offset + index])} << (index * 8);
    return value;
}

std::array<unsigned char, 32> sha256(std::span<const char> bytes) {
    if (bytes.size() > std::numeric_limits<ULONG>::max())
        throw std::runtime_error("ELF exceeds the prepared TLS hash size limit");
    std::array<unsigned char, 32> digest{};
    const auto status = BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
        reinterpret_cast<unsigned char*>(const_cast<char*>(bytes.data())),
        static_cast<ULONG>(bytes.size()), digest.data(), static_cast<ULONG>(digest.size()));
    if (status < 0) throw std::runtime_error("Cannot hash prepared TLS input");
    return digest;
}

bool digest_matches(std::span<const char> plan, size_t offset,
                    const std::array<unsigned char, 32>& digest) {
    return std::memcmp(plan.data() + offset, digest.data(), digest.size()) == 0;
}

std::vector<winand::elf::Image::PreparedTlsPatch> read_records(
    std::span<const char> payload, size_t count) {
    constexpr size_t record_size = kTlsRecordSize;
    if (count > payload.size() / record_size || count * record_size != payload.size())
        throw std::runtime_error("Invalid prepared TLS record payload size");

    std::vector<winand::elf::Image::PreparedTlsPatch> result;
    result.reserve(count);
    for (size_t index = 0; index < count; ++index) {
        const auto record = payload.subspan(index * record_size, record_size);
        const auto* bytes = reinterpret_cast<const unsigned char*>(record.data());
        const uint8_t is_fs = bytes[16];
        const uint8_t instruction_size = bytes[17];
        const uint8_t thunk_size = bytes[18];
        if (is_fs > 1 || instruction_size < 5 || instruction_size > 15 ||
            thunk_size < sizeof(uintptr_t))
            throw std::runtime_error("Invalid prepared TLS template record");

        winand::elf::Image::PreparedTlsPatch patch{};
        patch.address = read_u64_le(record, 0);
        patch.thunk_address = read_u64_le(record, 8);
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

} // namespace

PackedTlsPlan ParsePackedTlsPlan(std::span<const char> plan,
                                 std::span<const char> original,
                                 std::optional<std::span<const char>> translated_syscall_image,
                                 std::chrono::steady_clock::duration* hash_time) {
    if (plan.size() < kHeaderSize)
        throw std::runtime_error("Invalid packed guest TLS header");
    const bool policy_checked_plan = std::memcmp(plan.data(), "WATLS005", 8) == 0;
    if (!policy_checked_plan)
        throw std::runtime_error(
            "Unsupported packed guest TLS plan; regenerate it with WATLS005");

    const size_t record_size = kTlsRecordSize;
    const uint32_t record_count = read_u32(plan, 8);
    const uint32_t syscall_count = read_u32(plan, 12);
    if (record_count > kMaximumRecords || syscall_count > kMaximumRecords)
        throw std::runtime_error("Invalid packed guest TLS record counts");

    const auto payload = plan.subspan(kHeaderSize);
    if (record_count > payload.size() / record_size)
        throw std::runtime_error("Invalid packed guest TLS payload size");
    const size_t records_size = static_cast<size_t>(record_count) * record_size;
    if (syscall_count > (payload.size() - records_size) / sizeof(uint64_t) ||
        payload.size() - records_size != static_cast<size_t>(syscall_count) * sizeof(uint64_t))
        throw std::runtime_error("Invalid packed guest TLS payload size");

    const auto hash_started = std::chrono::steady_clock::now();
    const auto source_digest = sha256(original);
    const auto payload_digest = sha256(payload);
    std::array<unsigned char, 32> translated_digest{};
    if (translated_syscall_image) translated_digest = sha256(*translated_syscall_image);
    if (hash_time) *hash_time += std::chrono::steady_clock::now() - hash_started;
    if (!digest_matches(plan, 16, source_digest) ||
        !digest_matches(plan, 80, payload_digest))
        throw std::runtime_error("Packed guest TLS source or payload digest mismatch");

    if (!translated_syscall_image) {
        if (!digest_matches(plan, 48, source_digest))
            throw std::runtime_error("Packed AOT empty syscall image digest mismatch");
    } else if (translated_syscall_image->size() != original.size() ||
               !digest_matches(plan, 48, translated_digest)) {
        throw std::runtime_error("Packed AOT syscall image digest mismatch");
    }

    PackedTlsPlan result;
    result.patches = read_records(payload.first(records_size), record_count);
    result.syscall_sites.reserve(syscall_count);
    for (size_t index = 0; index < syscall_count; ++index)
        result.syscall_sites.push_back(read_u64_le(payload, records_size + index * sizeof(uint64_t)));
    for (const auto& patch : result.patches)
        (patch.fs ? result.fs_sites : result.gs_sites).push_back(patch.address);
    return result;
}

} // namespace winand::runtime
