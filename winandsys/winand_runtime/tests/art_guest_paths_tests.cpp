#include "art_guest_paths.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

class TemporaryDirectory {
public:
    TemporaryDirectory() {
        const auto base = fs::temp_directory_path() /
            (L"winand-art-guest-path-test-" + std::to_wstring(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        for (unsigned attempt = 0; attempt < 16; ++attempt) {
            path_ = base;
            path_ += L"-" + std::to_wstring(attempt);
            if (fs::create_directory(path_)) return;
        }
        throw std::runtime_error("Cannot create isolated OAT path test directory");
    }

    ~TemporaryDirectory() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }

    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

int main() {
    const TemporaryDirectory temporary;
    const auto& root = temporary.path();
    const auto data = root / L"data";
    const auto system = root / L"system";
    const auto app = root / L"app";
    const auto outside_root = root / L"outside";
    const auto oat = data / L"dalvik-cache" / L"x86_64" / L"sample.odex";
    const auto app_oat = app / L"oat" / L"x86_64" / L"sample.odex";
    const auto system_oat = system / L"framework" / L"oat" / L"x86_64" / L"framework.odex";
    const auto apex_oat = system / L"apex" / L"com.android.art" / L"javalib" /
        L"oat" / L"x86_64" / L"boot.odex";
    const auto outside_oat = outside_root / L"sample.odex";
    fs::create_directories(oat.parent_path());
    fs::create_directories(app_oat.parent_path());
    fs::create_directories(system_oat.parent_path());
    fs::create_directories(apex_oat.parent_path());
    fs::create_directories(outside_oat.parent_path());
    std::ofstream(oat).put('x');
    std::ofstream(app_oat).put('x');
    std::ofstream(system_oat).put('x');
    std::ofstream(apex_oat).put('x');
    std::ofstream(outside_oat).put('x');
    std::ofstream(data / L"dalvik-cache" / L"x86_64" / L"sample.vdex").put('x');

    const std::vector<fs::path> allowed{app};
    const auto drive = app_oat.root_name().string();
    const auto app_guest = "/mnt/" + drive.substr(0, 1) + "/" +
        app_oat.relative_path().generic_string();
    const auto outside_guest = "/mnt/" + drive.substr(0, 1) + "/" +
        outside_oat.relative_path().generic_string();
    const auto data_package = data / L"packages" / L"org.example.app" / L"source" / L"package-0.apk";
    const auto stable_guest = winand::runtime::HostPathToGuestPath(data_package, data);
    const auto outside_mounted = winand::runtime::HostPathToGuestPath(outside_oat, data);
    const auto data_image = winand::runtime::ResolveGuestOatPath(
        "/data/dalvik-cache/x86_64/sample.odex", data, system, allowed);
    const auto app_image = winand::runtime::ResolveGuestOatPath(
        app_guest, data, system, allowed);
    const auto system_image = winand::runtime::ResolveGuestOatPath(
        "/system/framework/oat/x86_64/framework.odex", data, system, allowed);
    const auto apex_image = winand::runtime::ResolveGuestOatPath(
        "/apex/com.android.art/javalib/oat/x86_64/boot.odex", data, system, allowed);
    const auto escaped = winand::runtime::ResolveGuestOatPath(
        "/data/../outside/sample.odex", data, system, allowed);
    const auto wrong_type = winand::runtime::ResolveGuestOatPath(
        "/data/dalvik-cache/x86_64/sample.vdex", data, system, allowed);
    const auto outside = winand::runtime::ResolveGuestOatPath(
        outside_guest, data, system, allowed);

    if (!data_image || *data_image != fs::weakly_canonical(oat) ||
        !app_image || *app_image != fs::weakly_canonical(app_oat) ||
        !system_image || *system_image != fs::weakly_canonical(system_oat) ||
        !apex_image || *apex_image != fs::weakly_canonical(apex_oat) ||
        escaped || wrong_type || outside || !stable_guest ||
        *stable_guest != L"/data/packages/org.example.app/source/package-0.apk" ||
        !outside_mounted || outside_mounted->empty() || outside_mounted->front() != L'/')
        throw std::runtime_error("Guest OAT path resolver accepted or rejected an invalid path");
}
