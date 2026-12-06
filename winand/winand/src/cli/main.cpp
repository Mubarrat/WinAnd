#include <crtdbg.h>
#include <stdlib.h>

#include "cli/commands/root.h"
#include "cli/output.h"
#include "encoding.h"

#include <iostream>
#include <sstream>
#include <string_view>
#include <vector>

int wmain(int argc, wchar_t **argv) {
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_DEBUG);
#endif
    using namespace winand::cli;
    bool json = false;
    bool version = false;
    bool after_separator = false;
    std::vector<std::string_view> utf8_arguments;
    std::vector<std::string> storage;
    storage.reserve(static_cast<size_t>(argc > 1 ? argc - 1 : 0));
    for (int index = 1; index < argc; ++index) {
        const std::wstring_view argument = argv[index] ? argv[index] : L"";
        if (!after_separator && argument == L"--")
            after_separator = true;
        if (!after_separator) {
            if (argument == L"--json" || argument == L"--json=true")
                json = true;
            if (argument == L"--version" || argument == L"-v")
                version = true;
        }
        storage.push_back(WideToUtf8(argument));
    }
    for (const auto &argument : storage)
        utf8_arguments.emplace_back(argument);
    JsonMode() = json;

    if (version) {
        if (json) {
            SetResult({{L"version", winand::Value{L"0.1.0"}}});
            EmitResult(0);
        } else {
            std::cout << "winand 0.1.0\n";
        }
        return 0;
    }

    std::ostringstream output;
    std::ostringstream diagnostics;
    try {
        SetResult({});
        const int result = RunArguments<winand::commands::schema::Root>(utf8_arguments, output, diagnostics);
        if (json) {
            if (result == 0 && !output.str().empty())
                SetResult({{L"help", winand::Value{winand::decode_text(output.str())}}});
            if (result != 0)
                EmitResult(result,
                           winand::decode_text(diagnostics.str().empty() ? "Command exited with a nonzero status"
                                                                         : diagnostics.str()));
            else
                EmitResult(0);
        } else {
            std::cout << output.str();
            if (result != 0 && diagnostics.str().empty())
                std::cerr << "Command exited with status " << result << '\n';
            else
                std::cerr << diagnostics.str();
        }
        return result;
    } catch (const std::exception &error) {
        if (json)
            EmitResult(1, winand::decode_text(error.what()));
        else
            std::cerr << error.what() << '\n';
        return 1;
    }
}
