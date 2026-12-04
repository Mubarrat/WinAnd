#include "libc/vfs/path.h"
#include "config.h"

#include <Windows.h>
#include <cstdlib>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <source_location>

namespace {

using namespace bionic::vfs;

const Mounts mounts{LR"(C:\users\guest\WinAnd\sdcard)",
                    LR"(C:\local\WinAnd\data)",
                    LR"(D:\WinAndSys\system)",
                    LR"(C:\temp\WinAnd)"};

void require(bool success, std::source_location location = std::source_location::current()) {
    if (success) return;
    std::fprintf(stderr, "%s:%u: check failed\n", location.file_name(), location.line());
    std::exit(EXIT_FAILURE);
}

void drive_paths_resolve_relative_segments() {
    // Arrange
    const std::string_view directory = "/mnt/c/Users/Guest";

    // Act
    const auto path = route_path(mounts, directory, "../Shared/./notes.txt");

    // Assert
    require(path && path->guest == "/mnt/c/Users/Shared/notes.txt");
    require(path->host == LR"(\\?\C:\Users\Shared\notes.txt)");
}

void android_aliases_share_their_configured_host_roots() {
    // Arrange
    const Mounts& config = mounts;

    // Act
    const auto sdcard = route_path(config, "/", "/sdcard/DCIM");
    const auto storage = route_path(config, "/", "/storage/emulated/0/DCIM");
    const auto data = route_path(config, "/", "/data/data/example/cache");
    const auto user = route_path(config, "/", "/data/user/0/example/cache");
    const auto temp = route_path(config, "/", "/data/local/tmp/file");
    const auto apex = route_path(config, "/", "/apex/runtime");
    const auto packages = route_path(config, "/", "/metadata/aconfig/maps/system.package.map");
    const auto flags = route_path(config, "/", "/metadata/aconfig/maps/system.flag.map");
    const auto values = route_path(config, "/", "/metadata/aconfig/boot/system.val");

    // Assert
    require(sdcard && storage && sdcard->host == storage->host);
    require(data && user && data->host == user->host);
    require(temp && temp->host == LR"(\\?\C:\temp\WinAnd\file)");
    require(apex && apex->host == LR"(\\?\D:\WinAndSys\system\apex\runtime)");
    require(packages && packages->host == LR"(\\?\D:\WinAndSys\system\etc\aconfig\package.map)");
    require(flags && flags->host == LR"(\\?\D:\WinAndSys\system\etc\aconfig\flag.map)");
    require(values && values->host == LR"(\\?\D:\WinAndSys\system\etc\aconfig\flag.val)");
}

void virtual_paths_have_no_host_filename() {
    // Arrange
    const std::string_view directory = "/proc/self";

    // Act
    const auto proc = route_path(mounts, directory, "maps");
    const auto device = route_path(mounts, directory, "/dev/urandom");

    // Assert
    require(proc && proc->kind == PathKind::proc && proc->guest == "/proc/self/maps");
    require(device && device->kind == PathKind::device && device->host.empty());
}

void host_path_syntax_cannot_bypass_mounts() {
    // Arrange
    const std::string_view directory = "/sdcard";

    // Act
    const auto alternate_stream = route_path(mounts, directory, "file:stream");
    const auto injected_separator = route_path(mounts, directory, "a\\b");
    const auto missing_mount = route_path(mounts, directory, "/sdcard-other/file");

    // Assert
    require(!alternate_stream && !injected_separator && !missing_mount);
}

void mount_config_overrides_only_valid_entries() {
    // Arrange
    wchar_t directory[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, directory, MAX_PATH);
    require(length > 0 && length < MAX_PATH);
    auto* separator = std::wcsrchr(directory, L'\\');
    require(separator != nullptr);
    *separator = L'\0';
    wchar_t config[MAX_PATH];
    require(GetTempFileNameW(directory, L"WVC", 0, config) != 0);
    wchar_t parent[MAX_PATH];
    require(GetTempFileNameW(directory, L"WVP", 0, parent) != 0);
    const auto parent_name = std::filesystem::path(parent).filename().string();
    {
        std::ofstream file(std::filesystem::path(parent), std::ios::binary);
        file << R"({"vfs":{"sdcard":"D:\\Old","temp":"E:\\Scratch"},"url":"https://example.test/*literal*/","enabled":true,"count":3})";
        require(file.good());
    }
    {
        std::ofstream file(std::filesystem::path(config), std::ios::binary);
        file << "{ /* child config */ \"parent\":\"" << parent_name << "\",\n"
             << R"("vfs":{"sdcard":"E:\\Media","data":"relative-path"} // keep defaults)";
        file << "\n}";
        require(file.good());
    }
    Mounts configured = mounts;

    // Act
    apply_mount_config(configured, config);
    const auto typed = winand::load_config(config);
    const auto path = route_path(configured, "/", "/storage/emulated/0/Download");
    const bool removed = DeleteFileW(config) != FALSE;
    const bool parent_removed = DeleteFileW(parent) != FALSE;

    // Assert
    require(removed && parent_removed);
    require(path && path->host == LR"(\\?\E:\Media\Download)");
    require(configured.data == mounts.data && configured.system == mounts.system);
    require(configured.temp == LR"(E:\Scratch)");
    require(typed && typed->boolean({L"enabled"}) == true && typed->number({L"count"}) == 3);
    require(typed->string({L"url"}) == L"https://example.test/*literal*/");
}

void android_package_cache_uses_private_data_mount() {
    // Arrange
    const std::string_view package = "/data/user/0/org.winand.fixture";

    // Act
    const auto cache = route_path(mounts, package, "cache/entry");
    const auto alias = route_path(mounts, "/", "/data/data/org.winand.fixture/cache/entry");

    // Assert
    require(cache && alias && cache->kind == PathKind::disk && cache->host == alias->host);
}

void installed_system_mount_follows_bionic_dll() {
    // Arrange
    wchar_t filename[32768];
    const auto dll = GetModuleHandleW(L"libbionic-win.dll");
    require(dll != nullptr);
    const DWORD length = GetModuleFileNameW(dll, filename, 32768);
    require(length && length < 32768);
    const auto root = std::filesystem::path(filename).parent_path().parent_path() / L"system";
    // The default applies when neither a mount override nor an adjacent config is supplied.
    if (GetEnvironmentVariableW(L"WINAND_SYS_INSTALL_DIR", nullptr, 0) ||
        GetEnvironmentVariableW(L"WINAND_SYSTEM", nullptr, 0) ||
        GetEnvironmentVariableW(L"WINAND_VFS_CONFIG", nullptr, 0))
        return;

    // Act
    const auto configured = load_mounts();
    const auto apex = route_path(configured, "/", "/apex/com.android.art/lib64/libart.so");

    // Assert
    require(configured.system == root.wstring());
    require(apex && apex->host == LR"(\\?\)" +
        (root / LR"(apex\com.android.art\lib64\libart.so)").wstring());
}

} // namespace

void run_vfs_path_tests() {
    drive_paths_resolve_relative_segments();
    android_aliases_share_their_configured_host_roots();
    virtual_paths_have_no_host_filename();
    host_path_syntax_cannot_bypass_mounts();
    mount_config_overrides_only_valid_entries();
    android_package_cache_uses_private_data_mount();
    installed_system_mount_follows_bionic_dll();
}
