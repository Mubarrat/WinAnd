#include "encoding.h"
#include "app_config.h"
#include "bionic_config.h"
#include "json.h"
#include "jsonc_edit.h"
#include "package_file.h"
#include "wfb11.h"

#include <windows.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <chrono>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <vector>

namespace {

void Require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void Wfb11EnvelopeValidation() {
    using namespace winand::wfb;
    WfbHeaderV11 header{};
    header.magic = kMagic;
    header.version = kVersion;
    header.header_size = sizeof(header);
    header.wuge_policy_version = 1;
    header.translator_version = 1;
    header.aosp_build_sha256[0] = 1;
    header.bionic_abi_sha256[0] = 2;
    header.metadata_ro = {0, 4096, kMetadataBase, kSlabAlignment, 0x02, 0};
    header.guest_source_ro = {kSlabAlignment, 4096, kSourceBase, kSlabAlignment, 0x02, 0};
    header.wuge_shadow_rx = {2 * kSlabAlignment, 4096, kShadowBase, kSlabAlignment, 0x20, 0};
    header.initialized_cow = {3 * kSlabAlignment, 4096, kInitializedBase, kSlabAlignment, 0x08, 0};
    header.host_got_cow = {4 * kSlabAlignment, 4096, kHostTableBase, kSlabAlignment, 0x08, 0};
    header.image_table_va = kMetadataBase + sizeof(header);
    header.image_count = 1;
    std::vector<char> file(5 * kSlabAlignment);
    const auto seal = [&](WfbHeaderV11 candidate) {
        std::memcpy(file.data(), &candidate, sizeof(candidate));
        candidate.bundle_content_sha256 = ComputeWfb11ContentDigest(file);
        std::memcpy(file.data(), &candidate, sizeof(candidate));
    };
    WfbHeaderV11 validated{};
    std::wstring error;
    seal(header);
    Require(ValidateWfb11Envelope(file, validated, error), "valid WFB1 v11 envelope");
    Require(validated.image_count == 1 && error.empty(), "validated header is returned");

    const auto rejected = [&](std::wstring_view reason) {
        Require(!ValidateWfb11Envelope(file, validated, error), "invalid WFB1 v11 envelope");
        Require(validated.magic == 0 && error.find(reason) != std::wstring::npos,
                "rejected header is cleared and the validation error is specific");
    };
    file[kSlabAlignment] ^= 1;
    rejected(L"digest mismatch");
    file[kSlabAlignment] ^= 1;
    auto malformed = header;
    malformed.guest_source_ro.file_offset = 0;
    seal(malformed);
    rejected(L"overlapping");
    malformed = header;
    malformed.wuge_shadow_rx.win32_protect = 0x40;
    seal(malformed);
    rejected(L"slab");
    malformed = header;
    malformed.image_table_va = kMetadataBase + header.metadata_ro.file_size - 8;
    malformed.image_count = 2;
    seal(malformed);
    rejected(L"table descriptor");
    malformed = header;
    malformed.phdr_table_va = header.image_table_va;
    malformed.phdr_count = 1;
    seal(malformed);
    rejected(L"Overlapping");
    malformed = header;
    malformed.flags = static_cast<std::uint64_t>(WfbFlags::HasPreZygoteVmHeap);
    seal(malformed);
    rejected(L"VM or shadow");
    file[kSlabAlignment - 1] = 1;
    seal(header);
    rejected(L"zero-filled");
    file[kSlabAlignment - 1] = 0;
    seal(header);
    const auto path = std::filesystem::temp_directory_path() /
        (L"winand-wfb11-" + std::to_wstring(::GetCurrentProcessId()) + L".bin");
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
        }
    } cleanup{path};
    constexpr std::array<char, 8> payload{};
    constexpr std::array<char, 16> boot_payload{'A', 'R', 'T', 0, 0, 0, 0, 0,
                                                'O', 'A', 'T', 0, 0, 0, 0, 0};
    const std::array<std::span<const char>, 5> slabs{
        payload, payload, payload, boot_payload, payload};
    auto boot_header = header;
    boot_header.flags = static_cast<std::uint64_t>(WfbFlags::HasPreRelocatedBoot);
    boot_header.boot_image_begin_va = kInitializedBase;
    boot_header.boot_image_size = 8;
    boot_header.boot_oat_begin_va = kInitializedBase + 8;
    boot_header.boot_oat_size = 8;
    Require(WriteWfb11Slabs(path, boot_header, slabs, error), "write WFB1 v11 mapping fixture");
    Wfb11DataViews views;
    if (!views.Open(path, error)) {
        std::wcerr << error << L'\n';
        Require(false, "map valid WFB1 v11 slabs");
    }
    const auto art = views.BootArt();
    const auto oat = views.BootOat();
    Require(reinterpret_cast<std::uintptr_t>(art.data()) == kInitializedBase &&
                art.size() == 8 && std::string_view(art.data(), 3) == "ART" &&
                reinterpret_cast<std::uintptr_t>(oat.data()) == kInitializedBase + 8 &&
                oat.size() == 8 && std::string_view(oat.data(), 3) == "OAT",
            "boot bytes are borrowed from the declared fixed ranges");
    MEMORY_BASIC_INFORMATION shadow{};
    Require(::VirtualQuery(reinterpret_cast<void*>(kShadowBase), &shadow, sizeof(shadow)) ==
                sizeof(shadow) && shadow.Protect == PAGE_READONLY,
            "WFB1 v11 data inspection never exposes executable shadows");
    views.Close();
    Require(views.BootArt().empty() && views.BootOat().empty() && views.header().magic == 0,
            "closed WFB1 v11 views expose no boot data");
    boot_header.boot_oat_begin_va = kInitializedBase;
    Require(!WriteWfb11Slabs(path, boot_header, slabs, error) &&
                error.find(L"Overlapping") != std::wstring::npos,
            "WFB1 v11 rejects overlapping boot data");
    void* collision = ::VirtualAlloc(reinterpret_cast<void*>(kInitializedBase),
        kSlabAlignment, MEM_RESERVE, PAGE_NOACCESS);
    Require(collision != nullptr, "reserve fixed address for collision test");
    const bool collision_rejected = !CheckWfb11DataMappings(path, error);
    ::VirtualFree(collision, 0, MEM_RELEASE);
    Require(collision_rejected && error.find(L"slab 3") != std::wstring::npos,
            "WFB1 v11 mapping detects address collision");
    Require(CheckWfb11DataMappings(path, error), "failed mapping releases prior views");
    file.pop_back();
    rejected(L"slab");
}

void JsonAndEncodingRoundTrip() {
    // Arrange
    const auto json = LR"({"app": {"label":"\ud83d\ude00",}, /* comment */ })";
    const auto encoding = winand::Encoding::Utf16BE;

    // Act
    const auto value = winand::JsoncDeserializer::Deserialize(json);
    const auto encoded = winand::encode_text(value.serialize(), encoding, true);
    const auto roundtrip = winand::JsonDeserializer::Deserialize(winand::decode_text(encoded));

    // Assert
    Require(winand::detect_encoding(encoded) == encoding, "UTF-16BE BOM was not retained");
    Require(roundtrip.string({L"app", L"label"}) == L"\U0001f600", "JSON lost a supplementary character");
}

void RejectTruncatedOverlay() {
    // Arrange
    constexpr char invalid[] = "WINANDPK\x01\0\0\0\x01\0\0\0\0\0\0\0\0\0\0\0";

    // Act
    bool rejected = false;
    try {
        winand::embedded_packages(std::span(invalid, sizeof(invalid) - 1));
    } catch (const std::runtime_error&) {
        rejected = true;
    }

    // Assert
    Require(rejected, "Overlay accepted an entry missing its header");
}

void JsonIndentationControlsWhitespace() {
    // Arrange
    const auto value = winand::Value::deserializeJson(LR"({"list":[{},[],{"text":"a b"}]})");
    const std::filesystem::path file = "json-formatting-test.json";

    // Act
    const auto compact = value.serialize(0);
    const auto pretty = value.serialize();
    const auto tabs = winand::JsonSerializer::Serialize(value, 255);
    const auto wide = winand::JsonSerializer::Serialize(winand::Value::deserializeJson(L"[1]"), 254);
    const auto saved = winand::JsonSerializer::Save(file, value, winand::Encoding::Utf8, 255);
    std::ifstream input(file, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    input.close();
    std::filesystem::remove(file);

    // Assert
    Require(compact == LR"({"list":[{},[],{"text":"a b"}]})", "Compact JSON changed string contents or added whitespace");
    Require(pretty.starts_with(L"{\n  \"list\": [\n    {},\n") && pretty.ends_with(L"}\n"),
        "Default JSON did not retain two-space indentation");
    Require(tabs == L"{\n\t\"list\": [\n\t\t{},\n\t\t[],\n\t\t{\n\t\t\t\"text\": \"a b\"\n\t\t}\n\t]\n}\n",
        "Tab indentation did not match nesting");
    Require(wide == L"[\n" + std::wstring(254, L' ') + L"1\n]\n", "254 did not produce spaces");
    Require(saved && winand::decode_text(bytes, winand::Encoding::Utf8) == tabs, "Save did not honor tab indentation");
}

void AppConfigSavePreservesJsoncCommentsAndStyle() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
        (L"winand-app-config-" + std::to_wstring(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup {
        fs::path root;
        ~Cleanup() {
            std::error_code ignored;
            fs::remove_all(root, ignored);
        }
    } cleanup{root};
    const auto app_dir = root / L"app";
    const auto working_dir = root / L"working";
    fs::create_directories(app_dir);
    fs::create_directories(working_dir);
    const auto executable = app_dir / L"weather.exe";
    const auto manual = app_dir / L"weather.exe.winand.jsonc";
    const auto parent = app_dir / L"base.jsonc";
    const auto new_config = app_dir / L"new-app.winand.jsonc";
    const auto write = [](const fs::path& file, std::string_view content) {
        std::ofstream stream(file, std::ios::binary | std::ios::trunc);
        stream.write(content.data(), static_cast<std::streamsize>(content.size()));
        Require(static_cast<bool>(stream), "Could not write app config test fixture");
    };

    write(parent, R"({"source":"parent","graphics":{"renderer":"software","scale":1}})");
    write(manual,
        "{\n"
        "  // Keep this user comment.\n"
        "  \"parent\": \"base.jsonc\",\n"
        "  \"source\": \"manual\",\n"
        "  \"runtime\": {\n"
        "    // Keep this runtime comment too.\n"
        "    \"label\": \"preserve\"\n"
        "  },\n"
        "  \"graphics\": {\n"
        "    \"scale\": 2\n"
        "  }\n"
        "}\n");

    std::wstring error;
    const auto merged = winand::load_app_config(executable, working_dir, &error);
    Require(merged.has_value(), "App config chain failed to load");
    Require(merged->string({L"source"}) == L"manual", "Manual config did not override its parent");
    Require(merged->string({L"graphics", L"renderer"}) == L"software", "Parent config value was lost");
    Require(merged->number({L"graphics", L"scale"}) == 2, "Manual config did not override its parent");

    Require(winand::save_app_config_string(manual, {L"runtime", L"winandsys"},
                                            L"runtime-path", &error),
        "Could not update the manual JSONC config");
    std::ifstream input(manual, std::ios::binary);
    const std::string saved{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    Require(saved.find("// Keep this user comment.") != std::string::npos &&
            saved.find("// Keep this runtime comment too.") != std::string::npos,
        "Saving JSONC removed user comments");
    Require(saved.find("\"runtime\": {\n    // Keep this runtime comment too.\n    \"label\": \"preserve\",\n    \"winandsys\": \"runtime-path\"\n  }") != std::string::npos,
        "Saving JSONC did not follow the file's two-space formatting");
    const auto updated = winand::load_app_config(executable, working_dir, &error);
    Require(updated && updated->string({L"runtime", L"winandsys"}) == L"runtime-path",
        "Updated runtime setting did not load through the manual config");

    const auto explicit_config = app_dir / L"custom.jsonc";
    write(explicit_config,
        "{\n"
        "  // Explicit path beats normal app config discovery.\n"
        "  \"graphics\": {\"renderer\": \"software\"}\n"
        "}\n");
    const auto explicit_loaded = winand::load_app_config(executable, working_dir, &error,
                                                          explicit_config);
    Require(explicit_loaded &&
            explicit_loaded->string({L"graphics", L"renderer"}) == L"software" &&
            !explicit_loaded->string({L"runtime", L"winandsys"}),
        "Explicit JSONC config path did not replace automatic config discovery");
    Require(!winand::load_app_config(executable, working_dir, &error,
                                      app_dir / L"missing.jsonc"),
        "Missing explicit config path was accepted");

    Require(winand::save_app_config_string(new_config, {L"runtime", L"winandsys"},
                                            L"new-runtime", &error),
        "Could not create a new manual JSONC config");
    std::ifstream new_input(new_config, std::ios::binary);
    const std::string created{std::istreambuf_iterator<char>(new_input), std::istreambuf_iterator<char>()};
    Require(created.find("\n\t\"runtime\": {\n\t\t\"winandsys\": \"new-runtime\"") != std::string::npos,
        "New JSONC config did not use tab indentation");

    const auto duplicate = winand::set_jsonc_string_value(
        LR"({"runtime":{"winandsys":"a","winandsys":"b"}})",
        {std::wstring_view(L"runtime"), std::wstring_view(L"winandsys")}, L"c", &error);
    Require(!duplicate, "JSONC edit accepted a duplicate path key");

    const auto starter = winand::default_app_config_text();
    const auto parsed_starter = winand::JsoncDeserializer::Deserialize(starter);
    Require(parsed_starter.lookup({L"runtime"}) && parsed_starter.lookup({L"graphics", L"renderer"}),
        "Default app config starter is invalid JSONC or missing its top-level sections");
}

void LocateOverlayBeforeCertificateTable() {
    // Arrange
    std::vector<char> image(320);
    const auto put = [&](size_t offset, unsigned value, unsigned width) {
        for (unsigned index = 0; index < width; ++index) {
            image[offset + index] = static_cast<char>(value & 0xff);
            value >>= 8;
        }
    };
    put(0, 0x5a4d, 2);
    put(60, 64, 4);
    put(64, 0x4550, 4);
    put(84, 232, 2);
    put(88, 0x20b, 2);
    put(196, 16, 4);
    constexpr char overlay[] =
        "\x08\0\0\0\x05\0\0\0\0\0\0\0"
        "base.apkhelloWINANDPK\x01\0\0\0\x01\0\0\0\x40\x01\0\0\0\0\0\0";
    image.insert(image.end(), overlay, overlay + sizeof(overlay) - 1);
    while (image.size() % 8)
        image.push_back(0);
    put(232, static_cast<unsigned>(image.size()), 4);
    put(236, 16, 4);
    image.resize(image.size() + 16);

    // Act
    const auto files = winand::embedded_packages(image);

    // Assert
    Require(winand::has_pe_certificate(image), "PE certificate directory was not recognized");
    Require(files.size() == 1 && files.front().name == L"base.apk", "Package before certificate was not found");
    const auto payload = files.front().bytes;
    Require(std::string_view(payload.data(), payload.size()) == "hello", "Certificate alignment changed payload bytes");
}

void IndexedPackageOverlayLocatesExpandedDataAndAppBundle() {
    std::vector<char> image{'M', 'Z', 's', 't', 'u', 'b'};
    const auto append_integer = [&](std::uint64_t value, size_t width) {
        for (size_t index = 0; index < width; ++index) {
            image.push_back(static_cast<char>(value & 0xff));
            value >>= 8;
        }
    };
    const auto append = [&](std::string_view value) {
        image.insert(image.end(), value.begin(), value.end());
    };

    // Decoy marker bytes in the expanded payload must not be mistaken for
    // the indexed app bundle.
    append("WINANDAB\0\0\0\0\0\0\0\0decoy");
    const auto expanded_start = image.size();
    append_integer(0, 4); // package index
    append_integer(0, 4); // container length
    append_integer(9, 4); // member name length
    append_integer(3, 8); // member size
    append("libfoo.so");
    append("elf");
    constexpr std::uint64_t allocation_granularity = 64 * 1024;
    const auto align_up = [=](std::uint64_t value) {
        return (value + allocation_granularity - 1) / allocation_granularity * allocation_granularity;
    };
    const auto footer_start = align_up(image.size() + 20 + 16) - 20 - 16;
    image.resize(static_cast<size_t>(footer_start), 0);
    append("WINANDEX");
    append_integer(1, 4);
    append_integer(expanded_start, 8);
    const auto app_bundle_offset = image.size();
    append("WINANDAB");
    append_integer(3, 8);
    append("wfb");
    append("WINANDI2");
    append_integer(app_bundle_offset, 8);
    const auto records_offset = image.size();
    append_integer(8, 4);
    append_integer(3, 8);
    append("base.apk");
    append("apk");
    append("WINANDPK");
    append_integer(1, 4);
    append_integer(1, 4);
    append_integer(records_offset, 8);

    const auto expanded = winand::expanded_packages(image);
    const auto bundle = winand::app_bundle(image);
    const auto packages = winand::embedded_packages(image);
    Require(winand::package_overlay_version(image) == 2,
        "WPK v2 index extension was not recognized");
    Require(expanded.size() == 1 && expanded.front().name == "libfoo.so" &&
        std::string_view(expanded.front().bytes.data(), expanded.front().bytes.size()) == "elf",
        "Indexed expanded package records were not located correctly");
    Require(bundle && bundle->offset == app_bundle_offset + 16 &&
        bundle->offset % allocation_granularity == 0 && bundle->size == 3 &&
        std::string_view(image.data() + bundle->offset, bundle->size) == "wfb",
        "Indexed app bundle did not resolve to its exact payload");
    Require(packages.size() == 1 && packages.front().name == L"base.apk",
        "WPK v2 package records were not decoded");
    const auto read_little_endian = [&](size_t offset, size_t width) {
        std::uint64_t value = 0;
        for (size_t index = 0; index < width; ++index)
            value |= std::uint64_t(static_cast<unsigned char>(image[offset + index])) << (index * 8);
        return value;
    };
    const auto legacy_footer_offset = image.size() - 24;
    Require(std::string_view(image.data() + legacy_footer_offset, 8) == "WINANDPK" &&
        read_little_endian(legacy_footer_offset + 8, 4) == 1 &&
        read_little_endian(legacy_footer_offset + 16, 8) == records_offset,
        "WPK v2 index extension did not preserve the original v1 footer for older runtimes");

    std::vector<char> package_only{'M', 'Z'};
    const auto append_package_only_integer = [&](std::uint64_t value, size_t width) {
        for (size_t index = 0; index < width; ++index) {
            package_only.push_back(static_cast<char>(value & 0xff));
            value >>= 8;
        }
    };
    package_only.insert(package_only.end(), {'W', 'I', 'N', 'A', 'N', 'D', 'I', '2'});
    append_package_only_integer(0, 8);
    const auto package_only_start = package_only.size();
    append_package_only_integer(8, 4);
    append_package_only_integer(1, 8);
    package_only.insert(package_only.end(), {'b', 'a', 's', 'e', '.', 'a', 'p', 'k', 'x'});
    package_only.insert(package_only.end(), {'W', 'I', 'N', 'A', 'N', 'D', 'P', 'K'});
    append_package_only_integer(1, 4);
    append_package_only_integer(1, 4);
    append_package_only_integer(package_only_start, 8);
    Require(winand::package_overlay_version(package_only) == 2 &&
        winand::expanded_packages(package_only).empty() && !winand::app_bundle(package_only),
        "WPK v2 without expanded data or an app bundle was misclassified");

    // Existing WPK v1 packages retain their scan-based compatibility path.
    std::vector<char> legacy{'M', 'Z'};
    const auto append_legacy_integer = [&](std::uint64_t value, size_t width) {
        for (size_t index = 0; index < width; ++index) {
            legacy.push_back(static_cast<char>(value & 0xff));
            value >>= 8;
        }
    };
    const auto append_legacy = [&](std::string_view value) {
        legacy.insert(legacy.end(), value.begin(), value.end());
    };
    const auto legacy_expanded_start = legacy.size();
    append_legacy_integer(0, 4);
    append_legacy_integer(0, 4);
    append_legacy_integer(9, 4);
    append_legacy_integer(3, 8);
    append_legacy("libfoo.so");
    append_legacy("elf");
    append_legacy("WINANDEX");
    append_legacy_integer(1, 4);
    append_legacy_integer(legacy_expanded_start, 8);
    append_legacy("WINANDAB");
    append_legacy_integer(3, 8);
    append_legacy("wfb");
    const auto legacy_records = legacy.size();
    append_legacy_integer(8, 4);
    append_legacy_integer(1, 8);
    append_legacy("base.apk");
    append_legacy("x");
    append_legacy("WINANDPK");
    append_legacy_integer(1, 4);
    append_legacy_integer(1, 4);
    append_legacy_integer(legacy_records, 8);
    const auto legacy_expanded = winand::expanded_packages(legacy);
    Require(winand::package_overlay_version(legacy) == 1 &&
        legacy_expanded.size() == 1 && legacy_expanded.front().name == "libfoo.so" &&
        !winand::app_bundle(legacy),
        "Legacy WPK v1 expanded package compatibility regressed");
}

void BionicConfigParsesExposureControls() {
    // Arrange: honest-by-default; only selectively-hidden keys are present.
    const auto document = winand::Value::deserializeJsonc(LR"({
        // keep the host visible by default; hide only these pieces
        "bionic": {
            "fileMapping": {"/sdcard/Download": "D:/Downloads"},
            "mountMntDrives": false,
            "processVisibility": "guest",
            "uid": 10123,
            "hostname": "pixel-host",
            "network": {"allowLan": false},
            "environment": {"MY_FLAG": "on"}
        }
    })");
    std::wstring error;

    // Act
    const auto parsed = winand::parse_bionic_config(document, &error);

    // Assert
    Require(parsed.has_value(), "Bionic config section failed to parse");
    Require(parsed->mount_mnt_drives == false, "mountMntDrives=false was lost");
    Require(parsed->process_visibility == L"guest", "processVisibility=guest was lost");
    Require(parsed->uid == 10123, "uid override was lost");
    Require(parsed->hostname == L"pixel-host", "hostname override was lost");
    Require(parsed->network_allow_lan == false && !parsed->network_allow_loopback,
        "Network toggles did not round-trip");
    Require(parsed->file_mapping.at(L"/sdcard/Download") == L"D:/Downloads",
        "fileMapping entry was lost");
    const auto assignments = winand::bionic_config_environment(*parsed);
    bool saw_mount = false, saw_visibility = false, saw_map = false;
    for (const auto& [name, value] : assignments) {
        if (name == L"WINAND_BIONIC_MOUNT_MNT" && value == L"0") saw_mount = true;
        if (name == L"WINAND_BIONIC_PROC_VISIBILITY" && value == L"guest") saw_visibility = true;
        if (name == L"WINAND_BIONIC_MAP_GUEST_0" && value == L"/sdcard/Download") saw_map = true;
    }
    Require(saw_mount && saw_visibility && saw_map, "Flattened BIONIC_* assignments are incomplete");

    // Invalid values are rejected, absent section stays honest-default.
    const auto invalid = winand::Value::deserializeJsonc(LR"({"bionic":{"processVisibility":"nope"}})");
    Require(!winand::parse_bionic_config(invalid, &error), "Invalid processVisibility was accepted");
    const auto absent = winand::parse_bionic_config(winand::Value::deserializeJsonc(L"{}"), &error);
    Require(absent && !absent->mount_mnt_drives && !absent->process_visibility,
        "Absent bionic section must keep honest defaults");
}

} // namespace

int main() {
    try {
        Wfb11EnvelopeValidation();
        JsonAndEncodingRoundTrip();
        RejectTruncatedOverlay();
        JsonIndentationControlsWhitespace();
        AppConfigSavePreservesJsoncCommentsAndStyle();
        BionicConfigParsesExposureControls();
        LocateOverlayBeforeCertificateTable();
        IndexedPackageOverlayLocatesExpandedDataAndAppBundle();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
