#include "package_launch.h"
#include "package_file.h"
#include "../../winand_framework/src/menu.h"

#include <filesystem>
#include <iostream>
#include <string_view>

namespace {

bool menu_preserves_command_state_and_handles_empty_popups() {
    using namespace winand::framework;
    // Arrange
    CMenu menu;
    const CAndroidPopupMenu::Item items[] = {{0, L"Copy & paste"}, {-1, L"Disabled", false}};
    CAndroidPopupMenu android_menu(items);
    CAndroidPopupMenu material(items, CAndroidPopupMenu::Presentation::AndroidMaterial);
    CAndroidPopupMenu empty({});

    // Act
    const bool inserted = menu.AppendCommand(7, L"Checked", false, true) && menu.AppendSeparator();
    const auto state = GetMenuState(menu.Handle(), 7, MF_BYCOMMAND);
    const auto cancelled = android_menu.Show(nullptr, POINT{});

    // Assert
    return inserted && GetMenuItemCount(menu.Handle()) == 2 && state != UINT(-1) &&
        (state & MF_GRAYED) && (state & MF_CHECKED) &&
        android_menu.IsValid() && material.IsValid() && !empty.IsValid() && !cancelled &&
        material.Style() == CAndroidPopupMenu::Presentation::AndroidMaterial;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (!menu_preserves_command_state_and_handles_empty_popups()) {
        std::cerr << "Native menu assertions failed\n";
        return 1;
    }
    const bool preview = argc == 4 && std::wstring_view(argv[3]) == L"--preview";
    if (argc != 2 && argc != 3 && !preview)
        return 1;

    // Arrange
    const std::filesystem::path folder(argv[1]);
    const auto library = folder / L"winand_runtime.dll";
    const auto module = LoadLibraryExW(library.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!module) {
        std::cerr << "Cannot load native runtime: " << GetLastError() << '\n';
        return 1;
    }
    const auto entry = reinterpret_cast<WinAndLaunchPackagesV1Fn>(GetProcAddress(module, "WinAndLaunchV1"));
    const auto entry_v2 = reinterpret_cast<WinAndLaunchPackagesV2Fn>(GetProcAddress(module, "WinAndLaunchPackagesV2"));
    const bool compatible = GetProcAddress(module, "WinAndLaunchPackagesV1") != nullptr;
    const WinAndPackageV1 package{L"base.apk", "base", 4};

    // Act
    const auto launch = [&](const WinAndPackageV1& guest) {
        const wchar_t* options[] = {L"--preview"};
        return entry ? entry(GetModuleHandleW(nullptr), argv[0], folder.c_str(), 1, &guest,
                             preview ? 1 : 0, preview ? options : nullptr) : 0;
    };
    if (preview) {
        const winand::PackageFile elf(argv[2]);
        const auto code = launch({L"fixture.so", elf.bytes().data(), elf.bytes().size()});
        FreeLibrary(module);
        return compatible && entry && code == 0 ? 0 : 1;
    }
    auto code = launch(package);
    if (code == 42 && entry_v2) {
        const WinAndAppMetadataV1 metadata{L"org.winand.fixture", L"org.winand.fixture.Main",
            nullptr, 0, 0, 35};
        const wchar_t* options[] = {L"--preview"};
        code = entry_v2(GetModuleHandleW(nullptr), argv[0], folder.c_str(), 1, &package, &metadata,
                        preview ? 1 : 0, preview ? options : nullptr);
    }
    if (code == 42 && argc == 3) {
        const winand::PackageFile elf(argv[2]);
        code = launch({L"fixture.so", elf.bytes().data(), elf.bytes().size()});
    }
    FreeLibrary(module);

    // Assert
    if (!compatible || !entry_v2 || code != 43) {
        std::cerr << "Native runtime did not pass the package to the framework bridge: " << code << '\n';
        return 1;
    }
    return 0;
}
