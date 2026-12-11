#include "app_oat_cache.h"

#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <fstream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <vector>

namespace winand::runtime {
namespace {

constexpr std::string_view kManifestMagic = "WNAOT001";
constexpr std::uint32_t kManifestVersion = 1;
constexpr std::size_t kMaxManifestBytes = 1024 * 1024;
constexpr std::size_t kMaxOptionsChars = 32 * 1024;
constexpr std::size_t kMaxApkCount = 64;
constexpr std::array<std::string_view, 5> kArtifactNames{
    "app.odex", "app.vdex", "app.odex.winand-tls.bin",
    "app.odex.winand-syscalls.elf", "app.odex.winand-syscalls.bin"};

[[noreturn]] void Fail(const char* message, NTSTATUS status = 0) {
    if (status != 0)
        throw std::runtime_error(std::string(message) + " (NTSTATUS " +
                                 std::to_string(static_cast<unsigned long>(status)) + ")");
    throw std::runtime_error(message);
}

void Check(NTSTATUS status, const char* message) {
    if (status < 0) Fail(message, status);
}

class Sha256 {
public:
    Sha256() {
        Check(::BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0),
              "Cannot open SHA-256 provider");
        DWORD object_size = 0;
        DWORD result_size = 0;
        Check(::BCryptGetProperty(algorithm_, BCRYPT_OBJECT_LENGTH,
                                  reinterpret_cast<PUCHAR>(&object_size), sizeof(object_size),
                                  &result_size, 0),
              "Cannot query SHA-256 object size");
        if (result_size != sizeof(object_size) || object_size > 1024 * 1024)
            Fail("Invalid SHA-256 object size");
        object_.resize(object_size);
        Check(::BCryptCreateHash(algorithm_, &hash_, object_.data(), object_size,
                                 nullptr, 0, 0),
              "Cannot create SHA-256 hash");
    }
    ~Sha256() {
        if (hash_) ::BCryptDestroyHash(hash_);
        if (algorithm_) ::BCryptCloseAlgorithmProvider(algorithm_, 0);
    }
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;

    void Add(std::span<const std::uint8_t> bytes) {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const auto amount = static_cast<ULONG>((std::min)(
                bytes.size() - offset, static_cast<std::size_t>(std::numeric_limits<ULONG>::max())));
            Check(::BCryptHashData(hash_, const_cast<PUCHAR>(bytes.data() + offset), amount, 0),
                  "Cannot update SHA-256 hash");
            offset += amount;
        }
    }
    std::array<std::uint8_t, 32> Finish() {
        std::array<std::uint8_t, 32> digest{};
        Check(::BCryptFinishHash(hash_, digest.data(), static_cast<ULONG>(digest.size()), 0),
              "Cannot finish SHA-256 hash");
        return digest;
    }

private:
    BCRYPT_ALG_HANDLE algorithm_{};
    BCRYPT_HASH_HANDLE hash_{};
    std::vector<std::uint8_t> object_;
};

int HexValue(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

std::array<std::uint8_t, 32> ParseDigest(std::string_view value) {
    if (value.size() != 64) Fail("SHA-256 value must contain 64 hexadecimal characters");
    std::array<std::uint8_t, 32> digest{};
    for (std::size_t index = 0; index < digest.size(); ++index) {
        const int high = HexValue(value[index * 2]);
        const int low = HexValue(value[index * 2 + 1]);
        if (high < 0 || low < 0) Fail("SHA-256 value contains a non-hexadecimal character");
        digest[index] = static_cast<std::uint8_t>((high << 4) | low);
    }
    return digest;
}

std::string Hex(std::span<const std::uint8_t> bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const auto byte : bytes) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 0xf]);
    }
    return result;
}

void AppendU32(std::vector<std::uint8_t>& output, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        output.push_back(static_cast<std::uint8_t>(value >> shift));
}

void AppendU64(std::vector<std::uint8_t>& output, std::uint64_t value) {
    for (unsigned shift = 0; shift < 64; shift += 8)
        output.push_back(static_cast<std::uint8_t>(value >> shift));
}

void AppendBytes(std::vector<std::uint8_t>& output, std::span<const std::uint8_t> bytes) {
    if (bytes.size() > kMaxManifestBytes || output.size() > kMaxManifestBytes - bytes.size())
        Fail("OAT cache manifest exceeds the size limit");
    output.insert(output.end(), bytes.begin(), bytes.end());
}

std::vector<std::uint8_t> SerializeIdentity(const AppOatCacheIdentity& identity) {
    if (identity.apk_sha256.empty() || identity.apk_sha256.size() > kMaxApkCount)
        Fail("OAT cache identity must contain between one and 64 APK hashes");
    if (identity.compiler_options.size() > kMaxOptionsChars ||
        identity.compiler_options.find(L'\0') != std::wstring::npos)
        Fail("OAT compiler options exceed the limit or contain NUL");

    std::vector<std::uint8_t> output;
    output.reserve(4 + identity.apk_sha256.size() * 32 + 136 +
                   identity.compiler_options.size() * sizeof(wchar_t));
    AppendU32(output, static_cast<std::uint32_t>(identity.apk_sha256.size()));
    for (const auto& apk : identity.apk_sha256) {
        const auto digest = ParseDigest(apk);
        AppendBytes(output, digest);
    }
    const auto system = ParseDigest(identity.system_sha256);
    const auto boot_image = ParseDigest(identity.boot_image_sha256);
    const auto runtime = ParseDigest(identity.runtime_sha256);
    const auto compiler = ParseDigest(identity.compiler_sha256);
    AppendBytes(output, system);
    AppendBytes(output, boot_image);
    AppendBytes(output, runtime);
    AppendBytes(output, compiler);
    AppendU32(output, identity.translator_version);
    AppendU32(output, static_cast<std::uint32_t>(identity.compiler_options.size()));
    const auto* option_bytes = reinterpret_cast<const std::uint8_t*>(identity.compiler_options.data());
    AppendBytes(output, {option_bytes, identity.compiler_options.size() * sizeof(wchar_t)});
    return output;
}

std::string IdentityKey(std::span<const std::uint8_t> identity_bytes) {
    Sha256 hash;
    hash.Add(identity_bytes);
    const auto digest = hash.Finish();
    return Hex(digest);
}

std::array<std::uint8_t, 32> HashFile(const std::filesystem::path& path) {
    HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) Fail("Cannot open OAT cache artifact");
    struct Handle { HANDLE value; ~Handle() { if (value != INVALID_HANDLE_VALUE) ::CloseHandle(value); } } close{file};
    Sha256 hash;
    std::vector<std::uint8_t> buffer(64 * 1024);
    for (;;) {
        DWORD read = 0;
        if (!::ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr))
            Fail("Cannot read OAT cache artifact");
        if (!read) break;
        hash.Add({buffer.data(), read});
    }
    return hash.Finish();
}

void FlushFile(const std::filesystem::path& path) {
    HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) Fail("Cannot open OAT cache artifact for flush");
    struct Handle { HANDLE value; ~Handle() { if (value != INVALID_HANDLE_VALUE) ::CloseHandle(value); } } close{file};
    if (!::FlushFileBuffers(file)) Fail("Cannot flush OAT cache artifact");
}

std::uint64_t FileSize(const std::filesystem::path& path) {
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes) ||
        (attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (attributes.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        Fail("OAT cache artifact is missing or is not a regular file");
    return (static_cast<std::uint64_t>(attributes.nFileSizeHigh) << 32) |
           attributes.nFileSizeLow;
}

struct Artifact {
    std::string_view name;
    std::uint64_t size;
    std::array<std::uint8_t, 32> digest;
};

std::vector<Artifact> InspectArtifacts(const std::filesystem::path& source) {
    const auto image = source / L"app.odex.winand-syscalls.elf";
    const auto plan = source / L"app.odex.winand-syscalls.bin";
    const bool has_image = std::filesystem::exists(image);
    const bool has_plan = std::filesystem::exists(plan);
    if (has_image != has_plan)
        Fail("OAT syscall image and plan must be published together");
    const std::size_t count = has_image ? kArtifactNames.size() : 3;
    std::vector<Artifact> result;
    result.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        const auto name = kArtifactNames[index];
        const auto path = source / std::filesystem::path(name);
        const auto size = FileSize(path);
        const auto digest = HashFile(path);
        if (!size) Fail("OAT cache artifact is empty");
        result.push_back({name, size, digest});
    }
    return result;
}

std::vector<std::uint8_t> MakeManifest(
    const std::string& key, std::span<const std::uint8_t> identity_bytes,
    const std::vector<Artifact>& artifacts) {
    std::vector<std::uint8_t> output;
    output.reserve(64 + identity_bytes.size() + artifacts.size() * 48);
    AppendBytes(output, {reinterpret_cast<const std::uint8_t*>(kManifestMagic.data()),
                         kManifestMagic.size()});
    AppendU32(output, kManifestVersion);
    const auto digest = ParseDigest(key);
    AppendBytes(output, digest);
    AppendU32(output, static_cast<std::uint32_t>(identity_bytes.size()));
    AppendBytes(output, identity_bytes);
    AppendU32(output, static_cast<std::uint32_t>(artifacts.size()));
    for (const auto& artifact : artifacts) {
        if (artifact.name.size() > UINT16_MAX) Fail("Invalid OAT cache artifact name");
        output.push_back(static_cast<std::uint8_t>(artifact.name.size()));
        output.push_back(static_cast<std::uint8_t>(artifact.name.size() >> 8));
        AppendBytes(output, {reinterpret_cast<const std::uint8_t*>(artifact.name.data()),
                             artifact.name.size()});
        AppendU64(output, artifact.size);
        AppendBytes(output, artifact.digest);
    }
    if (output.size() > kMaxManifestBytes) Fail("OAT cache manifest exceeds the size limit");
    return output;
}

class Cursor {
public:
    explicit Cursor(std::span<const std::uint8_t> input) : input_(input) {}
    std::span<const std::uint8_t> Take(std::size_t count) {
        if (count > input_.size() - offset_) Fail("Truncated OAT cache manifest");
        const auto result = input_.subspan(offset_, count);
        offset_ += count;
        return result;
    }
    std::uint32_t U32() {
        const auto bytes = Take(4);
        return static_cast<std::uint32_t>(bytes[0]) |
               (static_cast<std::uint32_t>(bytes[1]) << 8) |
               (static_cast<std::uint32_t>(bytes[2]) << 16) |
               (static_cast<std::uint32_t>(bytes[3]) << 24);
    }
    std::uint64_t U64() {
        const auto bytes = Take(8);
        std::uint64_t value = 0;
        for (unsigned index = 0; index < 8; ++index)
            value |= static_cast<std::uint64_t>(bytes[index]) << (index * 8);
        return value;
    }
    bool Empty() const noexcept { return offset_ == input_.size(); }
private:
    std::span<const std::uint8_t> input_;
    std::size_t offset_ = 0;
};

std::vector<std::uint8_t> ReadManifest(const std::filesystem::path& path) {
    const auto size = FileSize(path);
    if (size > kMaxManifestBytes) Fail("OAT cache manifest exceeds the size limit");
    std::ifstream file(path, std::ios::binary);
    if (!file) Fail("Cannot open OAT cache manifest");
    std::vector<std::uint8_t> contents(static_cast<std::size_t>(size));
    if (size && !file.read(reinterpret_cast<char*>(contents.data()), static_cast<std::streamsize>(size)))
        Fail("Cannot read OAT cache manifest");
    return contents;
}

std::optional<AppOatCacheFiles> ValidateDirectory(
    const std::filesystem::path& directory, const std::string& key,
    const AppOatCacheIdentity& identity) {
    try {
        const auto manifest = ReadManifest(directory / L"manifest.bin");
        Cursor cursor(manifest);
        if (std::string_view(reinterpret_cast<const char*>(cursor.Take(kManifestMagic.size()).data()),
                             kManifestMagic.size()) != kManifestMagic ||
            cursor.U32() != kManifestVersion)
            Fail("Invalid OAT cache manifest header");

        const auto manifest_key = cursor.Take(32);
        const auto expected_key = ParseDigest(key);
        if (!std::equal(manifest_key.begin(), manifest_key.end(), expected_key.begin()))
            Fail("OAT cache manifest key mismatch");

        const auto expected_identity = SerializeIdentity(identity);
        const auto identity_size = cursor.U32();
        if (identity_size > kMaxManifestBytes)
            Fail("OAT cache identity exceeds the manifest limit");
        const auto manifest_identity = cursor.Take(identity_size);
        if (manifest_identity.size() != expected_identity.size() ||
            !std::equal(manifest_identity.begin(), manifest_identity.end(), expected_identity.begin()) ||
            IdentityKey(manifest_identity) != key)
            Fail("OAT cache identity mismatch");

        const auto artifact_count = cursor.U32();
        if (artifact_count != 3 && artifact_count != 5)
            Fail("Invalid OAT cache artifact count");
        for (std::size_t index = 0; index < artifact_count; ++index) {
            const auto name_size_bytes = cursor.Take(2);
            const auto name_size = static_cast<std::size_t>(name_size_bytes[0]) |
                                   (static_cast<std::size_t>(name_size_bytes[1]) << 8);
            const auto name_bytes = cursor.Take(name_size);
            const std::string_view name(reinterpret_cast<const char*>(name_bytes.data()), name_bytes.size());
            if (name != kArtifactNames[index]) Fail("Unexpected OAT cache artifact name");
            const auto size = cursor.U64();
            const auto digest = cursor.Take(32);
            const auto path = directory / std::filesystem::path(name);
            if (!size || FileSize(path) != size) Fail("OAT cache artifact size mismatch");
            const auto actual_digest = HashFile(path);
            if (!std::equal(digest.begin(), digest.end(), actual_digest.begin()))
                Fail("OAT cache artifact hash mismatch");
        }
        if (!cursor.Empty()) Fail("Trailing bytes in OAT cache manifest");

        AppOatCacheFiles result;
        result.directory = directory;
        result.odex = directory / L"app.odex";
        result.vdex = directory / L"app.vdex";
        result.tls_plan = directory / L"app.odex.winand-tls.bin";
        if (artifact_count == 5) {
            result.translated_odex = directory / L"app.odex.winand-syscalls.elf";
            result.syscall_plan = directory / L"app.odex.winand-syscalls.bin";
        }
        return result;
    } catch (...) {
        return std::nullopt;
    }
}

bool IsReparsePoint(const std::filesystem::path& path) {
    const DWORD attributes = ::GetFileAttributesW(path.c_str());
    return attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

std::optional<AppOatCacheFiles> FindValidGeneration(
    const std::filesystem::path& key_directory, const std::string& key,
    const AppOatCacheIdentity& identity) {
    std::error_code error;
    if (!std::filesystem::is_directory(key_directory, error) || error || IsReparsePoint(key_directory))
        return std::nullopt;
    for (std::filesystem::directory_iterator it(key_directory, error), end;
         !error && it != end; it.increment(error)) {
        if (!it->is_directory(error) || error || IsReparsePoint(it->path())) continue;
        if (auto valid = ValidateDirectory(it->path(), key, identity)) return valid;
    }
    return std::nullopt;
}

void RemoveAbandonedTemporaryGenerations(const std::filesystem::path& key_directory) {
    std::error_code error;
    std::vector<std::filesystem::path> abandoned;
    for (std::filesystem::directory_iterator it(key_directory, error), end;
         !error && it != end; it.increment(error)) {
        const auto name = it->path().filename().wstring();
        if (!name.starts_with(L".tmp-")) continue;
        const DWORD attributes = ::GetFileAttributesW(it->path().c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) !=
                FILE_ATTRIBUTE_DIRECTORY)
            continue;
        abandoned.push_back(it->path());
    }
    for (const auto& path : abandoned) {
        std::error_code remove_error;
        std::filesystem::remove_all(path, remove_error);
    }
}

class KeyLock {
public:
    explicit KeyLock(const std::filesystem::path& path) {
        handle_ = ::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) Fail("Cannot open OAT cache lock");
        OVERLAPPED overlapped{};
        if (!::LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK, 0, MAXDWORD, MAXDWORD, &overlapped)) {
            const DWORD error = ::GetLastError();
            ::CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
            throw std::system_error(static_cast<int>(error), std::system_category(),
                                    "Cannot lock OAT cache key");
        }
        overlapped_ = overlapped;
    }
    ~KeyLock() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            ::UnlockFileEx(handle_, 0, MAXDWORD, MAXDWORD, &overlapped_);
            ::CloseHandle(handle_);
        }
    }
    KeyLock(const KeyLock&) = delete;
    KeyLock& operator=(const KeyLock&) = delete;
private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    OVERLAPPED overlapped_{};
};

void WriteManifest(const std::filesystem::path& path, std::span<const std::uint8_t> bytes) {
    HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (file == INVALID_HANDLE_VALUE) Fail("Cannot create OAT cache manifest");
    struct Handle { HANDLE value; ~Handle() { if (value != INVALID_HANDLE_VALUE) ::CloseHandle(value); } } close{file};
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        DWORD written = 0;
        const auto amount = static_cast<DWORD>((std::min)(
            bytes.size() - offset, static_cast<std::size_t>(MAXDWORD)));
        if (!::WriteFile(file, bytes.data() + offset, amount, &written, nullptr) || !written)
            Fail("Cannot write OAT cache manifest");
        offset += written;
    }
    if (!::FlushFileBuffers(file)) Fail("Cannot flush OAT cache manifest");
}

std::wstring UniqueGenerationName() {
    static std::atomic<std::uint64_t> sequence{};
    return L"generation-" + std::to_wstring(::GetCurrentProcessId()) + L"-" +
           std::to_wstring(::GetTickCount64()) + L"-" +
           std::to_wstring(sequence.fetch_add(1, std::memory_order_relaxed));
}

} // namespace

std::string ComputeAppOatCacheKey(const AppOatCacheIdentity& identity) {
    const auto serialized = SerializeIdentity(identity);
    return IdentityKey(serialized);
}

std::string Sha256FileHex(const std::filesystem::path& path) {
    return Hex(HashFile(path));
}

AppOatCacheFiles PublishAppOatCacheGeneration(
    const std::filesystem::path& root, const std::string& key,
    const AppOatCacheIdentity& identity,
    const std::filesystem::path& generated_directory) {
    if (root.empty() || !root.is_absolute()) Fail("OAT cache root must be an absolute path");
    const auto identity_bytes = SerializeIdentity(identity);
    if (IdentityKey(identity_bytes) != key) Fail("OAT cache key does not match its identity");
    (void)ParseDigest(key);

    std::filesystem::create_directories(root);
    const auto key_directory = root / std::filesystem::path(key);
    std::filesystem::create_directories(key_directory);
    if (IsReparsePoint(key_directory)) Fail("OAT cache key directory cannot be a reparse point");
    KeyLock lock(root / (std::filesystem::path(key + ".lock")));
    if (IsReparsePoint(key_directory)) Fail("OAT cache key directory cannot be a reparse point");
    RemoveAbandonedTemporaryGenerations(key_directory);
    if (const auto existing = FindValidGeneration(key_directory, key, identity)) return *existing;

    const auto artifacts = InspectArtifacts(generated_directory);
    const auto manifest = MakeManifest(key, identity_bytes, artifacts);
    const auto temporary = key_directory / (L".tmp-" + UniqueGenerationName());
    const auto destination = key_directory / UniqueGenerationName();
    std::filesystem::create_directory(temporary);
    struct Cleanup {
        std::filesystem::path path;
        bool keep = false;
        ~Cleanup() {
            if (!keep) {
                std::error_code ignored;
                std::filesystem::remove_all(path, ignored);
            }
        }
    } cleanup{temporary};

    for (const auto& artifact : artifacts) {
        const auto source = generated_directory / std::filesystem::path(artifact.name);
        const auto target = temporary / std::filesystem::path(artifact.name);
        if (!std::filesystem::copy_file(source, target, std::filesystem::copy_options::none))
            Fail("Cannot copy OAT cache artifact");
        FlushFile(target);
        if (FileSize(target) != artifact.size || HashFile(target) != artifact.digest)
            Fail("OAT cache artifact changed during publication");
    }
    WriteManifest(temporary / L"manifest.bin", manifest);
    if (!::MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH))
        throw std::system_error(static_cast<int>(::GetLastError()), std::system_category(),
                                "Cannot atomically publish OAT cache generation");
    cleanup.keep = true;
    const auto published = ValidateDirectory(destination, key, identity);
    if (!published) Fail("Published OAT cache generation failed validation");
    return *published;
}

std::optional<AppOatCacheFiles> ValidateAppOatCacheGeneration(
    const std::filesystem::path& root, const std::string& key,
    const AppOatCacheIdentity& identity) {
    try {
        if (root.empty() || !root.is_absolute() || key != ComputeAppOatCacheKey(identity))
            return std::nullopt;
        return FindValidGeneration(root / std::filesystem::path(key), key, identity);
    } catch (...) {
        return std::nullopt;
    }
}

} // namespace winand::runtime
