#include "app_oat_cache.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <exception>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class TemporaryDirectory {
public:
    TemporaryDirectory() {
        static std::atomic<unsigned long> sequence{};
        path_ = std::filesystem::temp_directory_path() /
            (L"winand-app-oat-cache-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
             std::to_wstring(sequence.fetch_add(1)));
        std::filesystem::create_directories(path_);
    }
    ~TemporaryDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    const std::filesystem::path& path() const noexcept { return path_; }
private:
    std::filesystem::path path_;
};

void Write(const std::filesystem::path& path, std::string_view contents) {
    std::ofstream file(path, std::ios::binary);
    file.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    if (!file) throw std::runtime_error("Could not write OAT cache test fixture");
}

std::uint32_t ReadU32(std::string_view bytes, std::size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 4)
        throw std::runtime_error("Truncated OAT cache test manifest");
    return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset])) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 1])) << 8) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 2])) << 16) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 3])) << 24);
}

winand::runtime::AppOatCacheIdentity Identity() {
    return {{std::string(64, '1'), std::string(64, '2')}, std::string(64, '3'),
            std::string(64, '4'), std::string(64, '5'), std::string(64, '6'),
            L"--compiler-filter=speed-profile", 1};
}

void CacheKeyChangesForEveryCompilerInput() {
    auto identity = Identity();
    const auto original = winand::runtime::ComputeAppOatCacheKey(identity);
    Require(original == winand::runtime::ComputeAppOatCacheKey(identity),
        "Identical compiler inputs produced different cache keys");

    auto changed = identity;
    changed.apk_sha256[0][0] = 'a';
    Require(original != winand::runtime::ComputeAppOatCacheKey(changed),
        "Base APK hash did not change the cache key");
    changed = identity;
    changed.apk_sha256[1][0] = 'a';
    Require(original != winand::runtime::ComputeAppOatCacheKey(changed),
        "Split APK hash did not change the cache key");
    changed = identity;
    changed.system_sha256[0] = 'a';
    Require(original != winand::runtime::ComputeAppOatCacheKey(changed),
        "System image hash did not change the cache key");
    changed = identity;
    changed.boot_image_sha256[0] = 'a';
    Require(original != winand::runtime::ComputeAppOatCacheKey(changed),
        "Boot image hash did not change the cache key");
    changed = identity;
    changed.runtime_sha256[0] = 'a';
    Require(original != winand::runtime::ComputeAppOatCacheKey(changed),
        "Runtime hash did not change the cache key");
    changed = identity;
    changed.compiler_sha256[0] = 'a';
    Require(original != winand::runtime::ComputeAppOatCacheKey(changed),
        "Compiler hash did not change the cache key");
    changed = identity;
    changed.compiler_options += L" --debuggable";
    Require(original != winand::runtime::ComputeAppOatCacheKey(changed),
        "Compiler options did not change the cache key");
    changed = identity;
    ++changed.translator_version;
    Require(original != winand::runtime::ComputeAppOatCacheKey(changed),
        "Translator version did not change the cache key");
}

void HashesInputFilesDeterministically() {
    TemporaryDirectory temp;
    const auto first = temp.path() / L"first.apk";
    const auto second = temp.path() / L"second.apk";
    Write(first, "apk-input");
    Write(second, "apk-input");
    const auto original = winand::runtime::Sha256FileHex(first);
    Require(original.size() == 64 && original == winand::runtime::Sha256FileHex(second),
        "Identical OAT inputs did not produce the same SHA-256");
    Write(second, "changed-input");
    Require(original != winand::runtime::Sha256FileHex(second),
        "Changed OAT input did not invalidate its SHA-256");
}

void PublishesAndValidatesOneCompleteGeneration() {
    TemporaryDirectory temp;
    const auto generated = temp.path() / L"generated";
    std::filesystem::create_directories(generated);
    Write(generated / L"app.odex", "odex-bytes");
    Write(generated / L"app.vdex", "vdex-bytes");
    Write(generated / L"app.odex.winand-tls.bin", "tls-plan");
    Write(generated / L"app.odex.winand-syscalls.elf", "translated-odex");
    Write(generated / L"app.odex.winand-syscalls.bin", "syscall-plan");

    const auto identity = Identity();
    const auto key = winand::runtime::ComputeAppOatCacheKey(identity);
    const auto published = winand::runtime::PublishAppOatCacheGeneration(
        temp.path() / L"cache", key, identity, generated);
    Require(std::filesystem::is_regular_file(published.odex) &&
            std::filesystem::is_regular_file(published.vdex) &&
            std::filesystem::is_regular_file(published.tls_plan) &&
            published.translated_odex && std::filesystem::is_regular_file(*published.translated_odex) &&
            published.syscall_plan && std::filesystem::is_regular_file(*published.syscall_plan),
        "Published cache generation is missing an artifact");

    const auto loaded = winand::runtime::ValidateAppOatCacheGeneration(
        temp.path() / L"cache", key, identity);
    Require(loaded && loaded->odex == published.odex &&
            loaded->translated_odex == published.translated_odex,
        "Complete cache generation did not validate");

    const auto reused = winand::runtime::PublishAppOatCacheGeneration(
        temp.path() / L"cache", key, identity, generated);
    Require(reused.directory == published.directory,
        "Valid cache generation was not reused");

    auto stale = identity;
    stale.apk_sha256[0][0] = 'f';
    Require(!winand::runtime::ValidateAppOatCacheGeneration(
                temp.path() / L"cache", key, stale),
        "Cache generation validated against a different source APK");
}

void RejectsTruncatedManifestAndCorruptedArtifact() {
    TemporaryDirectory temp;
    const auto generated = temp.path() / L"generated";
    std::filesystem::create_directories(generated);
    Write(generated / L"app.odex", "odex-bytes");
    Write(generated / L"app.vdex", "vdex-bytes");
    Write(generated / L"app.odex.winand-tls.bin", "tls-plan");

    const auto identity = Identity();
    const auto key = winand::runtime::ComputeAppOatCacheKey(identity);
    auto published = winand::runtime::PublishAppOatCacheGeneration(
        temp.path() / L"cache", key, identity, generated);
    Write(published.directory / L"manifest.bin", "WNAOT001");
    Require(!winand::runtime::ValidateAppOatCacheGeneration(
                temp.path() / L"cache", key, identity),
        "Truncated cache manifest was accepted");

    published = winand::runtime::PublishAppOatCacheGeneration(
        temp.path() / L"cache", key, identity, generated);
    Write(published.odex, "corrupted");
    Require(!winand::runtime::ValidateAppOatCacheGeneration(
                temp.path() / L"cache", key, identity),
        "Modified ODEX artifact was accepted");
}

void RejectsDuplicateManifestArtifactNames() {
    TemporaryDirectory temp;
    const auto generated = temp.path() / L"generated";
    std::filesystem::create_directories(generated);
    Write(generated / L"app.odex", "odex-bytes");
    Write(generated / L"app.vdex", "vdex-bytes");
    Write(generated / L"app.odex.winand-tls.bin", "tls-plan");
    const auto identity = Identity();
    const auto key = winand::runtime::ComputeAppOatCacheKey(identity);
    const auto published = winand::runtime::PublishAppOatCacheGeneration(
        temp.path() / L"cache", key, identity, generated);
    const auto manifest_path = published.directory / L"manifest.bin";
    std::ifstream input(manifest_path, std::ios::binary);
    std::string manifest((std::istreambuf_iterator<char>(input)), {});
    const auto identity_size = ReadU32(manifest, 44);
    const auto records_start = 48 + identity_size + 4;
    const auto first_name_size = static_cast<unsigned char>(manifest[records_start]) |
        (static_cast<unsigned char>(manifest[records_start + 1]) << 8);
    const auto second_record = records_start + 2 + first_name_size + 8 + 32;
    const auto second_name_size = static_cast<unsigned char>(manifest[second_record]) |
        (static_cast<unsigned char>(manifest[second_record + 1]) << 8);
    Require(first_name_size == 8 && second_name_size == first_name_size,
        "Unexpected OAT cache artifact manifest fixture layout");
    manifest.replace(second_record + 2, second_name_size,
                     manifest.substr(records_start + 2, first_name_size));
    Write(manifest_path, manifest);
    Require(!winand::runtime::ValidateAppOatCacheGeneration(
                temp.path() / L"cache", key, identity),
        "A cache manifest containing a duplicate artifact name was accepted");
}

void FailedPublicationDoesNotExposePartialGeneration() {
    TemporaryDirectory temp;
    const auto generated = temp.path() / L"incomplete";
    std::filesystem::create_directories(generated);
    Write(generated / L"app.odex", "odex-bytes");
    Write(generated / L"app.vdex", "vdex-bytes");
    const auto identity = Identity();
    const auto key = winand::runtime::ComputeAppOatCacheKey(identity);
    bool rejected = false;
    try {
        (void)winand::runtime::PublishAppOatCacheGeneration(
            temp.path() / L"cache", key, identity, generated);
    } catch (const std::exception&) {
        rejected = true;
    }
    Require(rejected, "Publication without a TLS plan was accepted");
    Require(!winand::runtime::ValidateAppOatCacheGeneration(
                temp.path() / L"cache", key, identity),
        "Failed publication exposed a partial OAT generation");
}

void RemovesInterruptedTemporaryGeneration() {
    TemporaryDirectory temp;
    const auto generated = temp.path() / L"generated";
    std::filesystem::create_directories(generated);
    Write(generated / L"app.odex", "odex-bytes");
    Write(generated / L"app.vdex", "vdex-bytes");
    Write(generated / L"app.odex.winand-tls.bin", "tls-plan");
    const auto identity = Identity();
    const auto key = winand::runtime::ComputeAppOatCacheKey(identity);
    const auto key_directory = temp.path() / L"cache" / std::filesystem::path(key);
    const auto abandoned = key_directory / L".tmp-interrupted-generation";
    std::filesystem::create_directories(abandoned);
    Write(abandoned / L"app.odex", "partial");

    (void)winand::runtime::PublishAppOatCacheGeneration(
        temp.path() / L"cache", key, identity, generated);
    Require(!std::filesystem::exists(abandoned),
        "An interrupted temporary OAT generation was not cleaned up");
}

void ConcurrentPublishersReuseOneGeneration() {
    TemporaryDirectory temp;
    const auto generated = temp.path() / L"generated";
    std::filesystem::create_directories(generated);
    Write(generated / L"app.odex", "odex-bytes");
    Write(generated / L"app.vdex", "vdex-bytes");
    Write(generated / L"app.odex.winand-tls.bin", "tls-plan");
    const auto identity = Identity();
    const auto key = winand::runtime::ComputeAppOatCacheKey(identity);
    const auto root = temp.path() / L"cache";
    std::vector<std::filesystem::path> published(2);
    std::vector<std::exception_ptr> failures(2);
    std::thread first([&] {
        try { published[0] = winand::runtime::PublishAppOatCacheGeneration(
            root, key, identity, generated).directory; }
        catch (...) { failures[0] = std::current_exception(); }
    });
    std::thread second([&] {
        try { published[1] = winand::runtime::PublishAppOatCacheGeneration(
            root, key, identity, generated).directory; }
        catch (...) { failures[1] = std::current_exception(); }
    });
    first.join();
    second.join();
    if (failures[0]) std::rethrow_exception(failures[0]);
    if (failures[1]) std::rethrow_exception(failures[1]);
    Require(published[0] == published[1],
        "Concurrent cache publishers returned different generations");
    std::size_t generation_count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(root / std::filesystem::path(key)))
        if (entry.is_directory() && entry.path().filename().wstring().starts_with(L"generation-"))
            ++generation_count;
    Require(generation_count == 1,
        "Concurrent cache publishers exposed more than one valid generation");
}

} // namespace

int main() {
    try {
        CacheKeyChangesForEveryCompilerInput();
        HashesInputFilesDeterministically();
        PublishesAndValidatesOneCompleteGeneration();
        RejectsTruncatedManifestAndCorruptedArtifact();
        RejectsDuplicateManifestArtifactNames();
        FailedPublicationDoesNotExposePartialGeneration();
        RemovesInterruptedTemporaryGeneration();
        ConcurrentPublishersReuseOneGeneration();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
