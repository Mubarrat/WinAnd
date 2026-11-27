#include "package_launch.h"

#include <cstdio>
#include <string_view>

extern "C" __declspec(dllexport) int WINAPI WinAndLaunchPackagesV1(
    HINSTANCE, const wchar_t* host, const wchar_t*, std::uint32_t count, const WinAndPackageV1* files,
    int argc, const wchar_t* const* argv) {
    if (count < 2 || std::wstring_view(files[0].name) != L"base.apk" ||
        std::wstring_view(files[1].name) != L"split.apk")
        return 80;
    if (files[0].size != 4 || std::string_view(static_cast<const char*>(files[0].data), 4) != "base")
        return 81;
    if (files[1].size != 5 || std::string_view(static_cast<const char*>(files[1].data), 5) != "split")
        return 82;
    if (argc < 2 || std::wstring_view(argv[argc - 1]) != L"--guest")
        return 83;
    if (std::wstring_view(host).ends_with(L"winand.exe")) {
        if (argc < 3 || argc > 4 || std::wstring_view(argv[1]) != L"--")
            return 84;
        if (argc == 4) {
            if (std::wstring_view(argv[2]) != L"--json")
                return 85;
            std::puts("guest CRT output");
            std::fflush(stdout);
            constexpr char message[] = "guest Win32 output\n";
            DWORD written = 0;
            WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), message, sizeof(message) - 1, &written, nullptr);
        }
    }
    return 42;
}
