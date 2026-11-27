#include "android_manifest.h"
#include "package_archive.h"
#include "package_file.h"
#include "zip_inflate.h"

#include <cstddef>
#include <cstdint>
#include <stdexcept>

namespace {

template<class Parse>
void ParseUntrusted(Parse parse) {
    try {
        parse();
    } catch (const std::runtime_error&) {
        // Parse errors are expected for malformed input.
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, size_t size) {
    const std::span<const char> bytes(reinterpret_cast<const char*>(data), size);
    constexpr size_t limit = 1024 * 1024;
    ParseUntrusted([&] { winand::embedded_packages(bytes); });
    ParseUntrusted([&] {
        const winand::cli::PackageArchive archive(bytes);
        const auto manifest = archive.Read("AndroidManifest.xml", limit);
        const auto resources = winand::cli::ReadAndroidResources(archive.Read("resources.arsc", limit));
        winand::cli::ReadAndroidManifest(manifest, false, resources);
        const auto bundle = archive.Read("base/manifest/AndroidManifest.xml", limit);
        const auto table = winand::cli::ReadAndroidProtoResources(archive.Read("base/resources.pb", limit));
        winand::cli::ReadAndroidManifest(bundle, true, table);
    });
    if (size > 1) {
        ParseUntrusted([&] { winand::cli::InflateZipMember(bytes.subspan(1), data[0]); });
        ParseUntrusted([&] { winand::cli::ReadAndroidManifest(bytes.subspan(1), (data[0] & 1) != 0, {}); });
    }
    return 0;
}
