#pragma once

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace winand::test {

struct Result {
    DWORD code;
    std::string output;
    std::string error;
};

inline void Require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

inline std::wstring Quote(std::wstring_view argument) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (const auto ch : argument) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        result.append(slashes * (ch == L'"' ? 2 : 1), L'\\');
        slashes = 0;
        if (ch == L'"')
            result += L'\\';
        result += ch;
    }
    result.append(slashes * 2, L'\\');
    return result + L'"';
}

inline Result Run(const std::filesystem::path& exe, const std::vector<std::wstring>& args,
                  const std::filesystem::path& output, DWORD timeout = 15000, bool separate_error = false) {
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    const auto device = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    &security, OPEN_EXISTING, 0, nullptr);
    Require(device != INVALID_HANDLE_VALUE, "Cannot open fixture input stream");
    const auto log = CreateFileW(output.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                 &security, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) {
        CloseHandle(device);
        throw std::runtime_error("Cannot open fixture output file");
    }
    auto error_path = output;
    error_path += L".stderr";
    const auto error_log = separate_error
        ? CreateFileW(error_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                      &security, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)
        : log;
    if (error_log == INVALID_HANDLE_VALUE) {
        CloseHandle(log);
        CloseHandle(device);
        throw std::runtime_error("Cannot open fixture stderr file");
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = device;
    startup.hStdOutput = log;
    startup.hStdError = error_log;
    PROCESS_INFORMATION process{};
    auto line = Quote(exe.wstring());
    for (const auto& arg : args)
        line += L' ' + Quote(arg);
    const auto launched = CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE,
                                         CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    CloseHandle(log);
    if (separate_error)
        CloseHandle(error_log);
    CloseHandle(device);
    Require(launched != FALSE, "Cannot launch fixture executable");
    CloseHandle(process.hThread);
    const bool finished = WaitForSingleObject(process.hProcess, timeout) == WAIT_OBJECT_0;
    DWORD code = 1;
    const bool got_status = finished && GetExitCodeProcess(process.hProcess, &code);
    if (!finished) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 1000);
    }
    CloseHandle(process.hProcess);
    Require(got_status, "Fixture process did not exit");
    std::ifstream input(output, std::ios::binary);
    std::string errors;
    if (separate_error) {
        std::ifstream error(error_path, std::ios::binary);
        errors.assign(std::istreambuf_iterator<char>(error), std::istreambuf_iterator<char>());
    }
    return {code, {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()}, std::move(errors)};
}

} // namespace winand::test
