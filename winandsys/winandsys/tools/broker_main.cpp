#include "winand/runtime_namespace.h"

#include <iostream>
#include <string_view>

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc != 3 || std::wstring_view(argv[1]) != L"--runtime-dir") {
            std::wcerr << L"Usage: winandsys.exe --runtime-dir <WinAndSys directory>\n";
            return 2;
        }
        return winand::ipc::RunBroker(argv[2]);
    } catch (const std::exception& error) {
        std::cerr << "winandsys broker startup failed: " << error.what() << '\n';
        return 1;
    }
}
