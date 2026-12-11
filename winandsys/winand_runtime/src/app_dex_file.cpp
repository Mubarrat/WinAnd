#include "app_dex_file.h"

#include <Windows.h>
#include <bcrypt.h>

#include <array>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <system_error>

namespace winand::runtime {

namespace {

using Digest = std::array<std::uint8_t, 32>;

Digest Hash(std::span<const char> bytes) {
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    DWORD object_size = 0;
    DWORD result_size = 0;
    std::vector<std::uint8_t> object;
    const auto close = [&] {
        if (hash) ::BCryptDestroyHash(hash);
        if (algorithm) ::BCryptCloseAlgorithmProvider(algorithm, 0);
    };
    if (::BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0 ||
        ::BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
            reinterpret_cast<PUCHAR>(&object_size), sizeof(object_size), &result_size, 0) < 0 ||
        result_size != sizeof(object_size) || object_size > 1024 * 1024) {
        close();
        throw std::runtime_error("Cannot initialize APK SHA-256 hashing");
    }
    object.resize(object_size);
    if (::BCryptCreateHash(algorithm, &hash, object.data(), object_size, nullptr, 0, 0) < 0) {
        close();
        throw std::runtime_error("Cannot create APK SHA-256 hash");
    }
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto amount = static_cast<ULONG>((std::min)(bytes.size() - offset,
            static_cast<std::size_t>(std::numeric_limits<ULONG>::max())));
        if (::BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data() + offset)),
                             amount, 0) < 0) {
            close();
            throw std::runtime_error("Cannot hash APK bytes");
        }
        offset += amount;
    }
    Digest digest{};
    if (::BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) {
        close();
        throw std::runtime_error("Cannot finish APK SHA-256 hash");
    }
    close();
    return digest;
}

std::string Hex(std::span<const std::uint8_t> bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const auto value : bytes) {
        result.push_back(digits[value >> 4]);
        result.push_back(digits[value & 0xf]);
    }
    return result;
}

std::wstring Wide(std::string_view value) {
    return {value.begin(), value.end()};
}

void WriteDurable(const std::filesystem::path& path, std::span<const char> bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
    HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        throw std::system_error(static_cast<int>(::GetLastError()), std::system_category(),
                                "Cannot reopen staged APK for flush");
    const bool flushed = ::FlushFileBuffers(file) != FALSE;
    const DWORD error = flushed ? ERROR_SUCCESS : ::GetLastError();
    ::CloseHandle(file);
    if (!flushed)
        throw std::system_error(static_cast<int>(error), std::system_category(),
                                "Cannot flush staged APK");
}

void ValidateDirectory(const std::filesystem::path& directory,
                       const std::vector<std::span<const char>>& bytes,
                       const std::vector<std::string>& hashes) {
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        const auto path = directory / (L"package-" + std::to_wstring(index) + L".apk");
        if (!std::filesystem::is_regular_file(path) || std::filesystem::is_symlink(path))
            throw std::runtime_error("Stable APK source set is incomplete or unsafe");
        std::ifstream input(path, std::ios::binary);
        std::vector<char> contents((std::istreambuf_iterator<char>(input)), {});
        if (input.bad() || contents.size() != bytes[index].size() ||
            Hex(Hash(contents)) != hashes[index])
            throw std::runtime_error("Stable APK source set does not match its content key");
    }
}

} // namespace

void MarkDexSourceReadOnly(const std::filesystem::path& path) {
    const DWORD attributes = ::GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        !::SetFileAttributesW(path.c_str(), attributes | FILE_ATTRIBUTE_READONLY)) {
        throw std::system_error(static_cast<int>(::GetLastError()), std::system_category(),
                                "Cannot mark staged APK read-only for ART DEX loading");
    }
}

void ClearDexSourceReadOnly(const std::filesystem::path& path) noexcept {
    DWORD attributes = ::GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_READONLY)) return;
    attributes &= ~FILE_ATTRIBUTE_READONLY;
    if (!attributes) attributes = FILE_ATTRIBUTE_NORMAL;
    ::SetFileAttributesW(path.c_str(), attributes);
}

AppDexSources PrepareAppDexSources(
    const std::filesystem::path& data_root, std::wstring_view package_id,
    const std::vector<std::span<const char>>& apk_bytes) {
    if (data_root.empty() || !data_root.is_absolute() || package_id.empty() || package_id.size() > 255 ||
        apk_bytes.empty() || apk_bytes.size() > 64)
        throw std::runtime_error("Invalid stable APK source-set request");
    for (const auto character : package_id) {
        if (!((character >= L'a' && character <= L'z') || (character >= L'A' && character <= L'Z') ||
              (character >= L'0' && character <= L'9') || character == L'_' || character == L'.'))
            throw std::runtime_error("Invalid package ID for stable APK sources");
    }
    AppDexSources result;
    result.sha256.reserve(apk_bytes.size());
    std::vector<Digest> digests;
    digests.reserve(apk_bytes.size());
    for (const auto bytes : apk_bytes) {
        if (bytes.empty() || bytes.size() > 1024ull * 1024 * 1024)
            throw std::runtime_error("APK source is empty or exceeds the 1 GiB limit");
        const auto digest = Hash(bytes);
        digests.push_back(digest);
        result.sha256.push_back(Hex(digest));
    }
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    DWORD object_size = 0;
    DWORD result_size = 0;
    if (::BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0 ||
        ::BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
            reinterpret_cast<PUCHAR>(&object_size), sizeof(object_size), &result_size, 0) < 0 ||
        result_size != sizeof(object_size) || object_size > 1024 * 1024)
        throw std::runtime_error("Cannot initialize APK source-set identity");
    std::vector<std::uint8_t> object(object_size);
    if (::BCryptCreateHash(algorithm, &hash, object.data(), object_size, nullptr, 0, 0) < 0) {
        ::BCryptCloseAlgorithmProvider(algorithm, 0);
        throw std::runtime_error("Cannot create APK source-set identity");
    }
    std::uint32_t count = static_cast<std::uint32_t>(digests.size());
    if (::BCryptHashData(hash, reinterpret_cast<PUCHAR>(&count), sizeof(count), 0) < 0) {
        ::BCryptDestroyHash(hash); ::BCryptCloseAlgorithmProvider(algorithm, 0);
        throw std::runtime_error("Cannot hash APK source-set count");
    }
    for (const auto& digest : digests) {
        if (::BCryptHashData(hash, const_cast<PUCHAR>(digest.data()),
                             static_cast<ULONG>(digest.size()), 0) < 0) {
            ::BCryptDestroyHash(hash); ::BCryptCloseAlgorithmProvider(algorithm, 0);
            throw std::runtime_error("Cannot hash APK source-set inputs");
        }
    }
    Digest set_digest{};
    const auto finish = ::BCryptFinishHash(hash, set_digest.data(),
        static_cast<ULONG>(set_digest.size()), 0);
    ::BCryptDestroyHash(hash);
    ::BCryptCloseAlgorithmProvider(algorithm, 0);
    if (finish < 0) throw std::runtime_error("Cannot finish APK source-set identity");

    const auto parent = data_root / L"packages" / std::wstring(package_id);
    result.directory = parent / Wide(Hex(set_digest));
    result.files.reserve(apk_bytes.size());
    for (std::size_t index = 0; index < apk_bytes.size(); ++index)
        result.files.push_back(result.directory / (L"package-" + std::to_wstring(index) + L".apk"));
    if (std::filesystem::exists(result.directory)) {
        ValidateDirectory(result.directory, apk_bytes, result.sha256);
        return result;
    }
    std::filesystem::create_directories(parent);
    std::uint64_t nonce{};
    if (::BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&nonce), sizeof(nonce),
                          BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        throw std::runtime_error("Cannot create temporary APK source-set name");
    const auto temporary = parent / (L".tmp-" + std::to_wstring(nonce));
    if (!std::filesystem::create_directory(temporary))
        throw std::runtime_error("Cannot create temporary APK source-set directory");
    try {
        for (std::size_t index = 0; index < apk_bytes.size(); ++index) {
            const auto path = temporary / (L"package-" + std::to_wstring(index) + L".apk");
            WriteDurable(path, apk_bytes[index]);
            MarkDexSourceReadOnly(path);
        }
        try {
            std::filesystem::rename(temporary, result.directory);
        } catch (...) {
            std::error_code exists_error;
            if (!std::filesystem::is_directory(result.directory, exists_error)) throw;
            for (std::size_t index = 0; index < apk_bytes.size(); ++index)
                ClearDexSourceReadOnly(temporary / (L"package-" + std::to_wstring(index) + L".apk"));
            std::filesystem::remove_all(temporary);
            ValidateDirectory(result.directory, apk_bytes, result.sha256);
        }
    } catch (...) {
        for (std::size_t index = 0; index < apk_bytes.size(); ++index)
            ClearDexSourceReadOnly(temporary / (L"package-" + std::to_wstring(index) + L".apk"));
        std::error_code ignored;
        std::filesystem::remove_all(temporary, ignored);
        throw;
    }
    return result;
}

} // namespace winand::runtime
