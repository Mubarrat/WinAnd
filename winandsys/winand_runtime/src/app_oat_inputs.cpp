#include "app_oat_inputs.h"

#include <algorithm>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <ranges>

namespace winand::runtime {
namespace {

constexpr std::size_t kMaxApkCount = 64;
constexpr std::size_t kMaxCentralDirectory = 64 * 1024 * 1024;
constexpr std::size_t kZipEndRecordSize = 22;
constexpr std::size_t kMaxCommentSize = 65535;

std::uint32_t Read32(std::span<const char> bytes, std::size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 4)
        throw std::runtime_error("Truncated APK ZIP structure");
    std::uint32_t result = 0;
    for (unsigned index = 0; index != 4; ++index)
        result |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + index]))
                  << (index * 8);
    return result;
}

std::uint16_t Read16(std::span<const char> bytes, std::size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 2)
        throw std::runtime_error("Truncated APK ZIP structure");
    return static_cast<std::uint16_t>(static_cast<unsigned char>(bytes[offset])) |
        static_cast<std::uint16_t>(static_cast<unsigned char>(bytes[offset + 1]) << 8);
}

bool IsDexName(std::string_view name) {
    if (!name.starts_with("classes") || !name.ends_with(".dex")) return false;
    const auto suffix = name.substr(7, name.size() - 7 - 4);
    return std::ranges::all_of(suffix, [](char value) { return value >= '0' && value <= '9'; });
}

std::size_t FindEndRecord(std::span<const char> tail, std::uint64_t archive_size) {
    if (tail.size() < kZipEndRecordSize || tail.size() > archive_size)
        throw std::runtime_error("APK is too short to contain a ZIP end record");
    for (std::size_t cursor = tail.size() - kZipEndRecordSize;; --cursor) {
        if (Read32(tail, cursor) == 0x06054b50 &&
            cursor + kZipEndRecordSize + Read16(tail, cursor + 20) == tail.size())
            return cursor;
        if (cursor == 0) break;
    }
    throw std::runtime_error("APK ZIP end record is missing or malformed");
}

bool DirectoryContainsDex(std::span<const char> directory, std::uint16_t entries) {
    std::size_t cursor = 0;
    bool contains_dex = false;
    for (std::size_t entry = 0; entry < entries; ++entry) {
        if (directory.size() - cursor < 46 || Read32(directory, cursor) != 0x02014b50)
            throw std::runtime_error("Malformed APK ZIP central directory");
        const auto name_length = Read16(directory, cursor + 28);
        const auto extra_length = Read16(directory, cursor + 30);
        const auto comment_length = Read16(directory, cursor + 32);
        const auto total = 46ull + name_length + extra_length + comment_length;
        if (total > directory.size() - cursor)
            throw std::runtime_error("Truncated APK ZIP central directory entry");
        const std::string_view name(directory.data() + cursor + 46, name_length);
        if (name.find('/') == name.npos && IsDexName(name)) contains_dex = true;
        cursor += static_cast<std::size_t>(total);
    }
    if (cursor != directory.size())
        throw std::runtime_error("APK ZIP central directory has trailing or missing entries");
    return contains_dex;
}

void ValidateEndRecord(std::span<const char> tail, std::size_t end_record,
                       std::uint64_t absolute_end_record) {
    if (Read16(tail, end_record + 4) != 0 || Read16(tail, end_record + 6) != 0 ||
        Read16(tail, end_record + 8) != Read16(tail, end_record + 10))
        throw std::runtime_error("Multi-disk or inconsistent APK ZIP archive is unsupported");
    const auto entries = Read16(tail, end_record + 10);
    const auto directory_size = Read32(tail, end_record + 12);
    const auto directory_start = Read32(tail, end_record + 16);
    if (entries == 0xffff || directory_size == 0xffffffff || directory_start == 0xffffffff)
        throw std::runtime_error("ZIP64 APK archives are unsupported for OAT input selection");
    if (directory_size > kMaxCentralDirectory || directory_start > absolute_end_record ||
        directory_size > absolute_end_record - directory_start ||
        directory_start + directory_size != absolute_end_record)
        throw std::runtime_error("APK ZIP central directory is invalid or exceeds limits");
}

} // namespace

bool ApkContainsDex(std::span<const char> archive) {
    const auto tail_size = (std::min)(archive.size(), kZipEndRecordSize + kMaxCommentSize);
    const auto tail_start = archive.size() - tail_size;
    const auto tail = archive.subspan(tail_start, tail_size);
    const auto end_record = FindEndRecord(tail, archive.size());
    const auto absolute_end_record = tail_start + end_record;
    ValidateEndRecord(tail, end_record, absolute_end_record);
    const auto entries = Read16(tail, end_record + 10);
    const auto directory_size = Read32(tail, end_record + 12);
    const auto directory_start = Read32(tail, end_record + 16);
    return DirectoryContainsDex(archive.subspan(directory_start, directory_size), entries);
}

bool ApkFileContainsDex(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot open APK to inspect dex entries");
    input.seekg(0, std::ios::end);
    const auto length = input.tellg();
    if (length < 0)
        throw std::runtime_error("APK size is invalid");
    const auto archive_size = static_cast<std::uint64_t>(length);
    const auto tail_size = static_cast<std::size_t>((std::min<std::uint64_t>)(archive_size,
        kZipEndRecordSize + kMaxCommentSize));
    std::vector<char> tail(tail_size);
    input.seekg(length - static_cast<std::streamoff>(tail_size), std::ios::beg);
    if (!tail.empty() && !input.read(tail.data(), static_cast<std::streamsize>(tail.size())))
        throw std::runtime_error("Cannot read APK ZIP end record");
    const auto tail_start = archive_size - tail.size();
    const auto end_record = FindEndRecord(tail, archive_size);
    const auto absolute_end_record = tail_start + end_record;
    ValidateEndRecord(tail, end_record, absolute_end_record);
    const auto entries = Read16(tail, end_record + 10);
    const auto directory_size = Read32(tail, end_record + 12);
    const auto directory_start = Read32(tail, end_record + 16);
    std::vector<char> directory(directory_size);
    input.seekg(static_cast<std::streamoff>(directory_start), std::ios::beg);
    if (!directory.empty() && !input.read(directory.data(), static_cast<std::streamsize>(directory.size())))
        throw std::runtime_error("Cannot read APK ZIP central directory");
    return DirectoryContainsDex(directory, entries);
}

AppOatCompilerInputs BuildAppOatCompilerInputs(
    std::span<const AppOatDexInput> apk_inputs) {
    if (apk_inputs.empty() || apk_inputs.size() > kMaxApkCount)
        throw std::runtime_error("App OAT generation requires one to 64 ordered APK inputs");
    if (apk_inputs.front().guest_path.empty())
        throw std::runtime_error("The base APK guest path is empty");
    AppOatCompilerInputs result;
    // DexClassLoader opens its elements one at a time. On the first base APK,
    // ART's OpenDexFilesFromOat context therefore contains an empty app
    // PathClassLoader followed by the empty system PathClassLoader. The input
    // APKs below are supplied separately as dex2oat inputs and must not be
    // repeated in the loader context.
    result.class_loader_context = L"PCL[];PCL[]";
    for (const auto& input : apk_inputs) {
        if (input.guest_path.empty())
            throw std::runtime_error("An APK guest path is empty");
        if (!input.contains_dex) continue;
        result.arguments.push_back(L"--dex-file=" + input.guest_path);
        result.arguments.push_back(L"--dex-location=" + input.guest_path);
    }
    if (result.arguments.empty())
        throw std::runtime_error("The package APK set does not contain any DEX code");
    return result;
}

} // namespace winand::runtime
