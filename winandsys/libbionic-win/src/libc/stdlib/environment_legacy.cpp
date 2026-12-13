#include "libc/stdlib.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include <Windows.h>

#include "libc/errno.h"

extern "C" char** bionic_environ;

int bionic_putenv(char* string) {
    if (!string) { errno = 22; return -1; }
    char* equals = std::strchr(string, '=');
    if (!equals || equals == string) { errno = 22; return -1; }
    const std::string_view name(string, static_cast<size_t>(equals - string));
    // Delegate to setenv with a copied value (putenv strings are not retained
    // by Bionic's setenv storage in this implementation).
    std::string value(equals + 1);
    return setenv(std::string(name).c_str(), value.c_str(), 1) == 0 ? 0 : -1;
}

int bionic_clearenv() {
    bionic_unsetenv("PATH");
    // Remove every entry by rebuilding the list empty via unsetenv loop.
    // bionic_environ changes as we iterate; snapshot names first.
    std::vector<std::string> names;
    if (bionic_environ) {
        for (auto** entry = bionic_environ; *entry; ++entry) {
            const char* equals = std::strchr(*entry, '=');
            names.emplace_back(*entry, equals ? static_cast<size_t>(equals - *entry) : std::strlen(*entry));
        }
    }
    for (const auto& name : names) bionic_unsetenv(name.c_str());
    return 0;
}

int bionic_system(const char* command) {
    if (!command) return 1; // shell available
    // Run through the host command interpreter and map the exit status to
    // the wait-style encoding Bionic exposes (WEXITSTATUS << 8).
    std::string line = "cmd.exe /c \"";
    // Escape embedded quotes minimally.
    for (const char* cursor = command; *cursor; ++cursor) {
        if (*cursor == '"') line += '\\';
        line += *cursor;
    }
    line += '"';
    STARTUPINFOA startup{};
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION info{};
    if (!CreateProcessA(nullptr, const_cast<char*>(line.c_str()), nullptr, nullptr, TRUE, 0, nullptr,
                        nullptr, &startup, &info)) {
        errno = 2;
        return -1;
    }
    WaitForSingleObject(info.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return static_cast<int>((code & 0xff) << 8);
}

int bionic_getloadavg(double loadavg[3], int nelem) {
    if (!loadavg || nelem < 1) { errno = 22; return -1; }
    // Windows has no load average; report zeros (Bionic guests accept this).
    for (int i = 0; i < nelem && i < 3; ++i) loadavg[i] = 0.0;
    return nelem < 3 ? nelem : 3;
}

int bionic_daemon(int nochdir, int noclose) {
    if (!nochdir) {
        wchar_t root[MAX_PATH] = L"\\";
        if (SetCurrentDirectoryW(root)) {}
    }
    if (!noclose) {
        // Detach std handles to NUL where possible.
        HANDLE null_handle = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (null_handle != INVALID_HANDLE_VALUE) {
            SetStdHandle(STD_INPUT_HANDLE, null_handle);
            SetStdHandle(STD_OUTPUT_HANDLE, null_handle);
            SetStdHandle(STD_ERROR_HANDLE, null_handle);
        }
    }
    return 0;
}
