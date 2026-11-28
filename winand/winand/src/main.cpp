#include <crtdbg.h>
#include <stdlib.h>
#include "app_commands.h"
#include "cli_output.h"
#include "doctor.h"
#include "encoding.h"
#include "runtime_commands.h"
#include "service_commands.h"

#include <iostream>
#include <sstream>
#include <string_view>
#include <vector>

namespace {

void EnableGlobalOptions(CLI::App& parent) {
    for (auto* command : parent.get_subcommands({})) {
        command->fallthrough();
        EnableGlobalOptions(*command);
    }
}

} // namespace

int main(int argc, char** argv) {
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_DEBUG);
#endif
    using namespace winand;
    using namespace winand::cli;

    CLI::App app{ "WinAnd", "winand" };
    app.require_subcommand(1, 1);
    app.set_version_flag("-v,--version", "0.1.0");
    app.add_flag("--json", JsonMode(), "Emit machine-readable JSON output");

    try {
        const auto args = app.ensure_utf8(argv);
        std::vector<char*> cli_args{args[0]};
        std::vector<std::string> forwarded;
        std::vector<std::string_view> command_words;
        bool seen_separator = false;
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg = args[i];
            if (!seen_separator && arg == "--") {
                seen_separator = true;
            } else if (seen_separator) {
                forwarded.emplace_back(arg);
            } else {
                cli_args.push_back(args[i]);
                // Detect JSON mode before CLI11 can produce help or a parse error.
                if (arg == "--json" || arg == "--json=true")
                    JsonMode() = true;
                if (arg != "--json" && !arg.starts_with("--json=") && command_words.size() < 2)
                    command_words.push_back(arg);
            }
        }
        const bool run = !command_words.empty() && (command_words[0] == "run" ||
            (command_words[0] == "app" && command_words.size() > 1 && command_words[1] == "run"));
        if (!run && !forwarded.empty())
            throw CLI::ExtrasError(forwarded);

        AddAppCommands(app, std::move(forwarded));
        AddRuntimeCommands(app);
        AddDoctorCommand(app);
        AddServiceCommands(app);
        EnableGlobalOptions(app);
        app.parse(static_cast<int>(cli_args.size()), cli_args.data());
        EmitResult(0);
    } catch (const CLI::ParseError& error) {
        if (!JsonMode())
            return app.exit(error);
        std::ostringstream output, diagnostics;
        const int code = app.exit(error, output, diagnostics);
        if (!code) {
            auto info = output.str();
            if (dynamic_cast<const CLI::CallForVersion*>(&error)) {
                while (!info.empty() && (info.back() == '\n' || info.back() == '\r'))
                    info.pop_back();
                SetResult({{L"version", Value{decode_text(info)}}});
            } else {
                SetResult({{L"help", Value{decode_text(info)}}});
            }
        }
        EmitResult(code, code ? decode_text(error.what()) : std::wstring{});
        return code;
    } catch (const std::exception& error) {
        if (JsonMode())
            EmitResult(1, decode_text(error.what()));
        else
            std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
