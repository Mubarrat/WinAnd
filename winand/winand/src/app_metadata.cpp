#include "app_build.h"

#include "android_manifest.h"
#include "app_icon.h"
#include "encoding.h"
#include "json.h"
#include "package_archive.h"
#include "package_file.h"

#include <algorithm>

namespace winand::cli {
namespace {

constexpr size_t manifest_limit = 4 * 1024 * 1024;
constexpr size_t resources_limit = 48 * 1024 * 1024;
constexpr size_t nested_apk_limit = 256 * 1024 * 1024;

void CopyField(std::wstring& target, const std::wstring& value) {
    if (target.empty() && !value.empty() && value.front() != L'@' && value.find(L'\0') == value.npos)
        target = value;
}

void MergeManifest(AppMetadata& metadata, const AndroidManifest& manifest) {
    CopyField(metadata.title, manifest.label);
    CopyField(metadata.product_name, manifest.label);
    CopyField(metadata.package_id, manifest.package);
    CopyField(metadata.launcher_activity, manifest.launcher_activity);
    CopyField(metadata.application_class, manifest.application_class);
    if (!metadata.application_theme)
        metadata.application_theme = manifest.application_theme;
    if (!metadata.activity_theme)
        metadata.activity_theme = manifest.activity_theme;
    if (!metadata.target_sdk_version)
        metadata.target_sdk_version = manifest.target_sdk_version;
    for (const auto& initializer : manifest.startup_initializers) {
        if (std::ranges::find(metadata.startup_initializers, initializer) ==
            metadata.startup_initializers.end())
            metadata.startup_initializers.push_back(initializer);
    }
    CopyField(metadata.company_name, manifest.publisher);
    CopyField(metadata.version, manifest.version_name);
    if (!metadata.version_code)
        metadata.version_code = manifest.version_code;
    for (const auto& extension : manifest.extensions) {
        if (std::ranges::find(metadata.extensions, extension) == metadata.extensions.end())
            metadata.extensions.push_back(extension);
    }
}

struct IconReferences {
    std::wstring icon;
    std::wstring round_icon;
};

void ReadArchive(std::span<const char> bytes, AppMetadata& metadata, IconReferences& references, bool allow_nested) {
    const PackageArchive archive(bytes);
    auto manifest = archive.Read("AndroidManifest.xml", manifest_limit);
    const bool bundle = manifest.empty();
    if (bundle)
        manifest = archive.Read("base/manifest/AndroidManifest.xml", manifest_limit);
    if (!manifest.empty()) {
        const auto table = archive.Read(bundle ? "base/resources.pb" : "resources.arsc", resources_limit);
        const auto resources = bundle ? ReadAndroidProtoResources(table) : ReadAndroidResources(table);
        const auto parsed = ReadAndroidManifest(manifest, bundle, resources);
        MergeManifest(metadata, parsed);
        if (references.icon.empty())
            references.icon = parsed.icon_id.empty() ? parsed.icon : parsed.icon_id;
        if (references.round_icon.empty())
            references.round_icon = parsed.round_icon_id.empty() ? parsed.round_icon : parsed.round_icon_id;
        // Android launchers prefer roundIcon when a package declares one. Use
        // that resource for the Windows host too, so the startup splash keeps
        // the app's intended circular artwork instead of clipping a square icon.
        if (metadata.icon.empty() && !parsed.round_icon.empty())
            metadata.icon = FindPackageIcon(archive, parsed.round_icon, bundle, resources, false);
        if (metadata.icon.empty())
            metadata.icon = FindPackageIcon(archive, parsed.icon, bundle, resources, false);
        if (metadata.icon.empty() && !references.icon.empty() && references.icon != parsed.icon)
            metadata.icon = FindPackageIcon(archive, references.icon, bundle, resources, false);
        if (metadata.icon.empty() && !references.round_icon.empty() && references.round_icon != parsed.round_icon)
            metadata.icon = FindPackageIcon(archive, references.round_icon, bundle, resources, false);
        if (metadata.icon.empty())
            metadata.icon = FindPackageIcon(archive, {}, bundle, resources, true);
        return;
    }

    if (!allow_nested)
        return;
    auto descriptor = archive.Read("manifest.json", manifest_limit);
    if (descriptor.empty())
        descriptor = archive.Read("info.json", manifest_limit);
    std::wstring package;
    if (!descriptor.empty()) {
        try {
            const auto value = JsonDeserializer::Deserialize(decode_text({descriptor.data(), descriptor.size()}));
            const auto field = [&](std::wstring_view key) { return value.string({key}).value_or(L""); };
            CopyField(metadata.title, field(L"name"));
            CopyField(metadata.product_name, metadata.title);
            CopyField(metadata.company_name, field(L"developer"));
            CopyField(metadata.version, field(L"version_name"));
            package = field(L"package_name");
            CopyField(metadata.package_id, package);
            const auto icon = field(L"icon");
            if (metadata.icon.empty() && !icon.empty())
                metadata.icon = FindPackageIcon(archive, icon, false, {}, false);
        } catch (const std::runtime_error&) {
            // The embedded APK can still provide metadata if the optional descriptor is unreadable.
        }
    }

    const auto expected_name = encode_text(package, Encoding::Utf8) + ".apk";
    std::string_view selected;
    unsigned rank = 0;
    for (const auto name : archive.Names()) {
        if (!name.ends_with(".apk"))
            continue;
        const auto file = name.substr(name.rfind('/') + 1);
        const unsigned score = file == "base.apk" || file == expected_name ? 4 :
            file == "base-master.apk" || file == "universal.apk" ? 3 :
            file.starts_with("split") || file.starts_with("config.") ? 1 : 2;
        if (score > rank) {
            rank = score;
            selected = name;
        }
    }
    if (!selected.empty())
        ReadArchive(archive.Read(selected, nested_apk_limit), metadata, references, false);
    if (metadata.icon.empty()) {
        for (const auto name : archive.Names()) {
            if (name == selected || !name.ends_with(".apk") ||
                (name.find("dpi") == name.npos && name.find("density") == name.npos))
                continue;
            ReadArchive(archive.Read(name, nested_apk_limit), metadata, references, false);
            if (!metadata.icon.empty())
                break;
        }
    }
    if (metadata.icon.empty())
        metadata.icon = FindPackageIcon(archive, {}, false, {}, true);
}

void FinishMetadata(AppMetadata& metadata, const std::filesystem::path& primary) {
    CopyField(metadata.title, metadata.package_id);
    CopyField(metadata.title, primary.stem().wstring());
    CopyField(metadata.product_name, metadata.title);
    if (metadata.version.empty())
        metadata.version = metadata.version_code ? std::to_wstring(metadata.version_code) : L"1.0.0.0";
}

void ReadBestEffort(std::span<const char> bytes, AppMetadata& metadata, IconReferences& references) {
    try {
        ReadArchive(bytes, metadata, references, true);
    } catch (const std::runtime_error&) {
        // Metadata is optional. The original payload is kept unchanged.
    }
}

} // namespace

AppMetadata ReadEmbeddedAppMetadata(std::span<const PackageView> packages) {
    AppMetadata metadata;
    IconReferences references;
    for (const auto& file : packages)
        ReadBestEffort(file.bytes, metadata, references);
    FinishMetadata(metadata, packages.front().name);
    return metadata;
}

AppMetadata ReadAppMetadata(std::span<const std::filesystem::path> packages) {
    AppMetadata metadata;
    IconReferences references;
    for (const auto& path : packages) {
        const PackageFile file(path);
        ReadBestEffort(file.bytes(), metadata, references);
    }
    FinishMetadata(metadata, packages.front());
    return metadata;
}

} // namespace winand::cli
