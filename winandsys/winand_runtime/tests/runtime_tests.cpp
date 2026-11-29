#include "package_launch.h"
#include "package_file.h"

#include <filesystem>
#include <iostream>
#include <string_view>

int wmain(int argc, wchar_t** argv) {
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
    if (code == 42 && argc == 3) {
        const winand::PackageFile elf(argv[2]);
        code = launch({L"fixture.so", elf.bytes().data(), elf.bytes().size()});
    }
    FreeLibrary(module);

    // Assert
    if (!compatible || code != 42) {
        std::cerr << "Native runtime did not pass the package to the framework bridge: " << code << '\n';
        return 1;
    }
    return 0;
}
