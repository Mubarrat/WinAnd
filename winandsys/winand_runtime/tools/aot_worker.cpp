#include "elf_bundle.h"
#include "guest_elf_process_api.h"
#include "wfb11.h"

#include <Windows.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <exception>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

bool ParseCount(const wchar_t* value, std::uint32_t maximum, std::uint32_t& result) {
    if (!value || !*value) return false;
    wchar_t* end = nullptr;
    errno = 0;
    const auto parsed = std::wcstoul(value, &end, 10);
    if (errno || !end || *end || parsed > maximum) return false;
    result = static_cast<std::uint32_t>(parsed);
    return true;
}

} // namespace

LONG WINAPI ReportUnhandledException(EXCEPTION_POINTERS* exception) {
    if (exception && exception->ExceptionRecord) {
        std::wcerr << L"winand_aot_worker: guest exception 0x" << std::hex
                   << exception->ExceptionRecord->ExceptionCode << L" at 0x"
                   << reinterpret_cast<std::uintptr_t>(exception->ExceptionRecord->ExceptionAddress);
        if (exception->ContextRecord)
            std::wcerr << L" (RIP=0x" << exception->ContextRecord->Rip << L")";
        std::wcerr << L'\n';
        std::wcerr.flush();
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

LONG CALLBACK ReportFirstChanceAccessViolation(EXCEPTION_POINTERS* exception) {
    if (!exception || !exception->ExceptionRecord ||
        exception->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION)
        return EXCEPTION_CONTINUE_SEARCH;
    char message[256]{};
    const auto address = exception->ExceptionRecord->ExceptionAddress;
    const auto instruction = exception->ContextRecord
        ? reinterpret_cast<void*>(exception->ContextRecord->Rip) : nullptr;
    const auto fault = exception->ExceptionRecord->NumberParameters > 1
        ? reinterpret_cast<void*>(exception->ExceptionRecord->ExceptionInformation[1]) : nullptr;
    HMODULE module{};
    char module_path[32768]{};
    if (instruction && ::GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(instruction), &module))
        ::GetModuleFileNameA(module, module_path, static_cast<DWORD>(sizeof(module_path)));
    const auto module_offset = module && instruction
        ? reinterpret_cast<std::uintptr_t>(instruction) - reinterpret_cast<std::uintptr_t>(module)
        : 0;
    const int length = std::snprintf(message, sizeof(message),
        "winand_aot_worker: access violation at %p (RIP=%p fault=%p module=%s+0x%llx)\r\n",
        address, instruction, fault, module_path,
        static_cast<unsigned long long>(module_offset));
    DWORD written = 0;
    const HANDLE output = ::GetStdHandle(STD_ERROR_HANDLE);
    if (length > 0 && output && output != INVALID_HANDLE_VALUE)
        ::WriteFile(output, message, static_cast<DWORD>(length), &written, nullptr);
    return EXCEPTION_CONTINUE_SEARCH;
}

int wmain(int argc, wchar_t** argv) {
    ::SetUnhandledExceptionFilter(ReportUnhandledException);
    if (argc >= 2 && std::wstring_view(argv[1]) == L"--validate-framework-bundle") {
        if (argc != 3) {
            std::wcerr << L"Usage: winand_aot_worker.exe --validate-framework-bundle <bundle>\n";
            return ERROR_INVALID_PARAMETER;
        }
        winand::elf::FrameworkBundle bundle;
        std::wstring error;
        if (!bundle.Open(argv[2], error)) {
            std::wcerr << error << L'\n';
            return ERROR_INVALID_DATA;
        }
        if (bundle.data().canonical_base != winand::elf::kBundleCanonicalBase) {
            std::wcerr << L"Expected a WFB1 v11 framework arena.\n";
            return ERROR_INVALID_DATA;
        }
        return 0;
    }
    if (argc >= 2 && std::wstring_view(argv[1]) == L"--validate-wfb11") {
        if (argc != 3) {
            std::wcerr << L"Usage: winand_aot_worker.exe --validate-wfb11 <bundle>\n";
            return ERROR_INVALID_PARAMETER;
        }
        try {
            std::wstring error;
            if (!winand::wfb::CheckWfb11DataMappings(argv[2], error)) {
                std::wcerr << error << L'\n';
                return ERROR_INVALID_DATA;
            }
            std::wcout << L"Validated WFB1 v11 envelope, file digest, and fixed data mappings.\n";
            return 0;
        } catch (const std::exception& failure) {
            std::cerr << failure.what() << '\n';
            return ERROR_OPEN_FAILED;
        }
    }
    if (argc >= 2 && std::wstring_view(argv[1]) == L"--capture-bundle") {
        // --capture-bundle <system-root> <framework-out> [app-out <lib-count> <libs...>]
        if (argc < 4) {
            std::wcerr << L"Usage: winand_aot_worker.exe --capture-bundle <system-root> "
                          L"<framework-out> [app-out <lib-count> <libs...>]\n";
            return ERROR_INVALID_PARAMETER;
        }
        std::vector<const wchar_t*> app_libs;
        const wchar_t* app_output = nullptr;
        if (argc > 4) {
            std::uint32_t count = 0;
            if (!ParseCount(argv[5], 4096, count) ||
                static_cast<std::uint64_t>(6) + count != static_cast<std::uint64_t>(argc)) {
                std::wcerr << L"Invalid app library list for --capture-bundle\n";
                return ERROR_INVALID_PARAMETER;
            }
            app_output = argv[4];
            for (std::uint32_t i = 0; i < count; ++i) app_libs.push_back(argv[6 + i]);
        }
        wchar_t error[4096]{};
        const wchar_t* framework_out =
            std::wstring_view(argv[3]) == L"-" ? nullptr : argv[3];
        const int result = WinAndCaptureBundleV1(argv[2], framework_out, app_output,
            static_cast<std::uint32_t>(app_libs.size()), app_libs.data(), error,
            static_cast<std::uint32_t>(std::size(error)));
        if (error[0]) std::wcerr << error << L'\n';
        return result;
    }
    char trace_exceptions[2]{};
    if (::GetEnvironmentVariableA("WINAND_AOT_TRACE_EXCEPTIONS", trace_exceptions,
                                  sizeof(trace_exceptions)) == 1 && trace_exceptions[0] == '1')
        ::AddVectoredExceptionHandler(1, ReportFirstChanceAccessViolation);
    if (argc < 5 || std::wstring_view(argv[1]) != L"--run-elf") {
        std::wcerr << L"Usage: winand_aot_worker.exe --run-elf <system-root> <elf-path> "
                      L"<argc> <args...> <envc> <environment...>\n";
        return ERROR_INVALID_PARAMETER;
    }
    std::uint32_t argument_count = 0;
    if (!ParseCount(argv[4], 4096, argument_count) || !argument_count ||
        static_cast<std::uint64_t>(5) + argument_count >= static_cast<std::uint64_t>(argc)) {
        std::wcerr << L"Invalid guest argument count.\n";
        return ERROR_INVALID_PARAMETER;
    }
    const auto environment_count_index = 5u + argument_count;
    std::uint32_t environment_count = 0;
    if (!ParseCount(argv[environment_count_index], 32768, environment_count) ||
        static_cast<std::uint64_t>(environment_count_index) + 1 + environment_count !=
            static_cast<std::uint64_t>(argc)) {
        std::wcerr << L"Invalid guest environment count.\n";
        return ERROR_INVALID_PARAMETER;
    }
    std::vector<const wchar_t*> arguments;
    std::vector<const wchar_t*> environment;
    arguments.reserve(argument_count);
    environment.reserve(environment_count);
    for (std::uint32_t index = 0; index < argument_count; ++index)
        arguments.push_back(argv[5 + index]);
    for (std::uint32_t index = 0; index < environment_count; ++index)
        environment.push_back(argv[environment_count_index + 1 + index]);

    wchar_t error[4096]{};
    const int result = WinAndRunGuestElfProcessV1(argv[2], argv[3], argument_count,
        arguments.data(), environment_count, environment.data(), error,
        static_cast<std::uint32_t>(std::size(error)));
    if (error[0]) std::wcerr << error << L'\n';
    return result ? result : ERROR_PROCESS_ABORTED;
}
