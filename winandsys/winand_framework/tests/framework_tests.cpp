#include "framework_session.h"
#include "startup_window.h"

#include <filesystem>
#include <iostream>

int wmain(int argc, wchar_t** argv) {
    if (argc != 2)
        return 1;

    // Arrange
    const std::filesystem::path folder(argv[1]);
    const WinAndPackageV1 package{L"base.apk", "base", 4};
    const WinAndGuestV1 guest{L"fixture.exe", folder.c_str(), 1, &package, 0, nullptr};
    winand::framework::Session session;
    std::wstring error;

    // Act
    const auto result = session.Start(guest, error);

    // Assert
    if (result != ERROR_NOT_SUPPORTED || error.find(L"ART framework bridge") == error.npos) {
        std::wcerr << error << L'\n';
        return 1;
    }

    // The loading window is independent of ART and must be disposable without
    // starting a VM or creating a DirectComposition surface.
    winand::framework::StartupWindow startup;
    if (!startup.Start(L"WinAnd startup test", L""))
        return 1;
    const RECT bounds = startup.Bounds();
    if (bounds.right <= bounds.left || bounds.bottom <= bounds.top)
        return 1;
    startup.Stop();
    return 0;
}
