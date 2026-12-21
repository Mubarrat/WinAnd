#include "app_build.h"
#include "package_archive.h"

#include "package_file.h"

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <shlobj.h>
#include <winver.h>

#include <algorithm>
#include <array>
#include <memory>
#include <stdexcept>
#include <vector>

namespace winand::cli {
namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<char>;
constexpr WORD language = 0x0409;

void Word(Bytes& bytes, WORD value) {
    bytes.push_back(static_cast<char>(value & 0xff));
    bytes.push_back(static_cast<char>(value >> 8));
}

void Align(Bytes& bytes) {
    while (bytes.size() % 4)
        bytes.push_back(0);
}

Bytes VersionBlock(std::wstring_view key, WORD type, WORD length, std::span<const char> value,
                   const std::vector<Bytes>& children = {}) {
    Bytes bytes;
    Word(bytes, 0);
    Word(bytes, length);
    Word(bytes, type);
    for (const auto ch : key)
        Word(bytes, ch);
    Word(bytes, 0);
    if (!value.empty()) {
        Align(bytes);
        bytes.insert(bytes.end(), value.begin(), value.end());
    }
    for (const auto& child : children) {
        Align(bytes);
        bytes.insert(bytes.end(), child.begin(), child.end());
    }
    if (bytes.size() > UINT16_MAX)
        throw std::runtime_error("Windows version resource is too large");
    const auto size = static_cast<WORD>(bytes.size());
    bytes[0] = static_cast<char>(size & 0xff);
    bytes[1] = static_cast<char>(size >> 8);
    return bytes;
}

Bytes VersionString(std::wstring_view key, const std::wstring& value) {
    if (value.size() >= UINT16_MAX)
        throw std::runtime_error("Windows version string is too large");
    const auto length = static_cast<WORD>(value.size() + 1);
    return VersionBlock(key, 1, length, {reinterpret_cast<const char*>(value.c_str()), length * sizeof(wchar_t)});
}

VS_FIXEDFILEINFO FixedVersion(std::wstring_view version, std::uint32_t version_code) {
    std::array<DWORD, 4> parts{};
    bool parsed = false;
    for (auto& part : parts) {
        const auto end = version.find_first_not_of(L"0123456789");
        const auto digits = version.substr(0, end);
        if (digits.empty())
            break;
        for (const auto digit : digits)
            part = std::min<DWORD>(UINT16_MAX, part * 10 + (digit - L'0'));
        parsed = true;
        if (end == version.npos || version[end] != L'.')
            break;
        version.remove_prefix(end + 1);
    }
    if (!parsed) {
        parts[0] = version_code >> 16;
        parts[1] = version_code & 0xffff;
    }

    VS_FIXEDFILEINFO info{};
    info.dwSignature = VS_FFI_SIGNATURE;
    info.dwStrucVersion = VS_FFI_STRUCVERSION;
    info.dwFileVersionMS = info.dwProductVersionMS = (parts[0] << 16) | parts[1];
    info.dwFileVersionLS = info.dwProductVersionLS = (parts[2] << 16) | parts[3];
    info.dwFileFlagsMask = VS_FFI_FILEFLAGSMASK;
    info.dwFileOS = VOS_NT_WINDOWS32;
    info.dwFileType = VFT_APP;
    return info;
}

void Update(HANDLE resources, LPCWSTR type, WORD id, std::span<const char> bytes) {
    if (bytes.size() > MAXDWORD ||
        !UpdateResourceW(resources, type, MAKEINTRESOURCEW(id), language,
                         const_cast<char*>(bytes.data()), static_cast<DWORD>(bytes.size())))
        throw std::runtime_error("Cannot update the executable's Windows resources");
}

void WriteVersion(HANDLE resources, const fs::path& output, const AppMetadata& data) {
    if (data.startup_initializers.size() > 256)
        throw std::runtime_error("Android package declares too many AndroidX Startup initializers");
    const auto version = data.version.empty() ? L"1.0.0.0" : data.version;
    const auto title = data.title.empty() ? output.stem().wstring() : data.title;
    const auto product = data.product_name.empty() ? title : data.product_name;
    const auto info = FixedVersion(version, data.version_code);
    std::vector<Bytes> strings{
        VersionString(L"FileDescription", title),
        VersionString(L"ProductName", product),
        VersionString(L"PackageId", data.package_id),
        VersionString(L"LauncherActivity", data.launcher_activity),
        VersionString(L"ApplicationClass", data.application_class),
        VersionString(L"ApplicationTheme", std::to_wstring(data.application_theme)),
        VersionString(L"ActivityTheme", std::to_wstring(data.activity_theme)),
        VersionString(L"TargetSdkVersion", std::to_wstring(data.target_sdk_version)),
        VersionString(L"StartupInitializerCount", std::to_wstring(data.startup_initializers.size())),
        VersionString(L"CompanyName", data.company_name),
        VersionString(L"FileVersion", version),
        VersionString(L"ProductVersion", version),
        VersionString(L"OriginalFilename", output.filename().wstring()),
    };
    for (size_t index = 0; index < data.startup_initializers.size(); ++index) {
        if (data.startup_initializers[index].empty() || data.startup_initializers[index].size() > 1024)
            throw std::runtime_error("AndroidX Startup initializer class name is invalid");
        strings.push_back(VersionString(L"StartupInitializer" + std::to_wstring(index),
                                        data.startup_initializers[index]));
    }
    const auto table = VersionBlock(L"040904B0", 1, 0, {}, strings);
    const char translation[] = {0x09, 0x04, static_cast<char>(0xb0), 0x04};
    const auto root = VersionBlock(L"VS_VERSION_INFO", 0, sizeof(info),
        {reinterpret_cast<const char*>(&info), sizeof(info)}, {
            VersionBlock(L"StringFileInfo", 1, 0, {}, {table}),
            VersionBlock(L"VarFileInfo", 1, 0, {}, {VersionBlock(L"Translation", 0, sizeof(translation), translation)}),
        });
    Update(resources, RT_VERSION, 1, root);
}

std::uint32_t ReadNumber(std::span<const char> bytes, size_t index, size_t width) {
    std::uint32_t result = 0;
    for (size_t byte = 0; byte < width; ++byte)
        result |= std::uint32_t(static_cast<unsigned char>(bytes[index + byte])) << (8 * byte);
    return result;
}

void WriteIcon(HANDLE resources, std::span<const char> bytes) {
    if (bytes.size() < 6 || ReadNumber(bytes, 0, 2) || ReadNumber(bytes, 2, 2) != 1)
        throw std::runtime_error("Expected a Windows .ico file");
    const auto count = ReadNumber(bytes, 4, 2);
    if (!count || count > 255 || count > (bytes.size() - 6) / 16)
        throw std::runtime_error("Invalid .ico image table");
    Bytes group(bytes.begin(), bytes.begin() + 6);
    for (size_t index = 0; index < count; ++index) {
        const size_t entry = 6 + 16 * index;
        const auto size = ReadNumber(bytes, entry + 8, 4);
        const auto offset = ReadNumber(bytes, entry + 12, 4);
        if (!size || offset < 6 + 16 * count || offset > bytes.size() || size > bytes.size() - offset)
            throw std::runtime_error("Invalid .ico image");
        const auto id = static_cast<WORD>(index + 1);
        Update(resources, RT_ICON, id, bytes.subspan(offset, size));
        const auto record = bytes.subspan(entry, 12);
        group.insert(group.end(), record.begin(), record.end());
        Word(group, id);
    }
    Update(resources, RT_GROUP_ICON, 1, group);
}

bool SameFile(const fs::path& left, const fs::path& right) {
    std::error_code error;
    return fs::equivalent(left, right, error);
}

struct Resource {
    WORD type;
    WORD id;
    WORD language;
    Bytes bytes;
};

struct ResourceNames {
    std::vector<Resource>& resources;
    bool failed = false;
};

BOOL CALLBACK ReadResourceLanguage(HMODULE image, LPCWSTR type, LPCWSTR name, WORD lang, LONG_PTR context) {
    auto& state = *reinterpret_cast<ResourceNames*>(context);
    const auto entry = FindResourceExW(image, type, name, lang);
    const auto size = entry ? SizeofResource(image, entry) : 0;
    const auto data = entry ? static_cast<const char*>(LockResource(LoadResource(image, entry))) : nullptr;
    if (!data || !size) {
        state.failed = true;
        return FALSE;
    }
    try {
        state.resources.push_back({static_cast<WORD>(reinterpret_cast<ULONG_PTR>(type)),
                                   static_cast<WORD>(reinterpret_cast<ULONG_PTR>(name)), lang,
                                   Bytes(data, data + size)});
    } catch (...) {
        state.failed = true;
        return FALSE;
    }
    return TRUE;
}

BOOL CALLBACK ReadResourceName(HMODULE image, LPCWSTR type, LPWSTR name, LONG_PTR context) {
    if (IS_INTRESOURCE(name))
        return EnumResourceLanguagesW(image, type, name, ReadResourceLanguage, context);
    return TRUE;
}

bool ReadStubResources(const fs::path& exe, std::vector<Resource>* resources) {
    const auto image = LoadLibraryExW(exe.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!image)
        return false;
    const auto manifest = FindResourceW(image, MAKEINTRESOURCEW(1), RT_MANIFEST);
    const auto raw = manifest ? static_cast<const char*>(LockResource(LoadResource(image, manifest))) : nullptr;
    // Retain the original stub manifest identity for compatibility with already-built EXEs.
    const bool recognized = raw && std::string_view(raw, SizeofResource(image, manifest))
        .find("<description>WinAnd Application Host</description>") != std::string_view::npos;
    bool failed = false;
    if (recognized && resources) {
        ResourceNames state{*resources};
        for (auto* type : {RT_VERSION, RT_ICON, RT_GROUP_ICON})
            EnumResourceNamesW(image, type, ReadResourceName, reinterpret_cast<LONG_PTR>(&state));
        failed = state.failed;
    }
    FreeLibrary(image);
    return recognized && !failed;
}

template<class Write>
void StageExecutable(const fs::path& stub, const fs::path& output, Write write) {
    GUID id{};
    wchar_t suffix[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, suffix, 40))
        throw std::runtime_error("Cannot generate a temporary build filename");
    auto temporary = output;
    temporary += suffix;
    try {
        fs::copy_file(stub, temporary);
        write(temporary);
        if (!MoveFileExW(temporary.c_str(), output.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("Cannot publish the executable. Close it and retry if it is running.");
        SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, output.c_str(), nullptr);
        SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, output.c_str(), nullptr);
    } catch (...) {
        std::error_code error;
        fs::remove(temporary, error);
        throw;
    }
}

template<class Write>
void EditResources(const fs::path& file, Write write) {
    const auto resources = BeginUpdateResourceW(file.c_str(), FALSE);
    if (!resources)
        throw std::runtime_error("Cannot open the stub's PE resources");
    try {
        write(resources);
    } catch (...) {
        EndUpdateResourceW(resources, TRUE);
        throw;
    }
    if (!EndUpdateResourceW(resources, FALSE))
        throw std::runtime_error("Cannot save Windows executable resources");
}

} // namespace

bool IsWinAndApp(const fs::path& exe) {
    if (!ReadStubResources(exe, nullptr))
        return false;
    const PackageFile file(exe);
    return !embedded_packages(file.bytes()).empty();
}

void BuildApp(const fs::path& stub, const fs::path& output, std::span<const fs::path> packages,
              const AppMetadata& metadata, ExpansionScan scan) {
    if (SameFile(stub, output))
        throw std::runtime_error("The output cannot overwrite winand_stub.exe");
    for (const auto& file : packages) {
        if (SameFile(file, output))
            throw std::runtime_error("The output cannot overwrite an input package");
    }
    StageExecutable(stub, output, [&](const fs::path& temporary) {
        EditResources(temporary, [&](HANDLE resources) {
            WriteVersion(resources, output, metadata);
            if (!metadata.icon.empty())
                WriteIcon(resources, metadata.icon);
        });
        std::vector<std::unique_ptr<PackageFile>> inputs;
        std::vector<PackageView> views;
        for (const auto& path : packages) {
            inputs.push_back(std::make_unique<PackageFile>(path));
            views.push_back({path.filename().wstring(), inputs.back()->bytes()});
        }
        const auto app_bundle_offset = AppendExpandedPackages(temporary, views, scan);
        append_package_views(temporary, views, app_bundle_offset);
    });
}

void UpdateApp(const fs::path& stub, const fs::path& exe) {
    std::vector<Resource> old_resources;
    if (SameFile(stub, exe) || !ReadStubResources(exe, &old_resources))
        throw std::runtime_error("The EXE was not built with winand_stub");
    StageExecutable(stub, exe, [&](const fs::path& temporary) {
        const PackageFile original(exe);
        const auto packages = embedded_packages(original.bytes());
        if (packages.empty())
            throw std::runtime_error("The EXE does not contain WinAnd packages");
        if (!old_resources.empty()) {
            EditResources(temporary, [&](HANDLE resources) {
                for (const auto& old : old_resources) {
                    if (!UpdateResourceW(resources, MAKEINTRESOURCEW(old.type), MAKEINTRESOURCEW(old.id), old.language,
                                         const_cast<char*>(old.bytes.data()), static_cast<DWORD>(old.bytes.size())))
                        throw std::runtime_error("Cannot preserve application resources");
                }
            });
        }
        const auto app_bundle_offset = AppendExpandedPackages(
            temporary, packages, ExpansionScan::Enabled);
        append_package_views(temporary, packages, app_bundle_offset);
    });
}

} // namespace winand::cli
