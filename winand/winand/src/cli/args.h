#pragma once

#include "cli/cli.h"
#include "cli/output.h"

#include <filesystem>
#include <string>
#include <vector>

namespace winand::args {
namespace cli = winand::cli;
namespace global {
using Json = cli::Flag<cli::Names<"--json">, cli::Description<"Emit machine-readable JSON output">>;
}
namespace app {
using File = cli::Positional<std::filesystem::path, "file", cli::Description<"Primary APK/package file">>;
using Packages = cli::Option<std::vector<std::filesystem::path>, cli::Names<"--package">,
                             cli::Description<"Additional split package file (repeatable)">>;
using Output = cli::Option<std::filesystem::path, cli::Names<"-o", "--o", "--out", "--output">,
                           cli::Description<"Exact output executable path">>;
using Directory = cli::Option<std::filesystem::path, cli::Names<"-d", "--dir", "--o-dir", "--out-dir", "--output-dir">,
                              cli::Description<"Output directory">>;
using NoScan =
    cli::Flag<cli::Names<"--no-scan">, cli::Description<"Skip ZIP expansion thresholds for trusted packages">>;
using System =
    cli::Flag<cli::Names<"--system">, cli::Description<"Install for all users (requires administrator privileges)">>;
using Target =
    cli::Positional<std::string, "target", cli::Description<"Installed app ID, package name, or executable path">>;
using User = cli::Flag<cli::Names<"--user">, cli::Description<"Use the per-user installation">>;
using ScopeSystem = cli::Flag<cli::Names<"--system">, cli::Description<"Use the system-wide installation">>;
using RuntimeFolder =
    cli::Option<std::filesystem::path, cli::Names<"--winandsys">, cli::Description<"WinAndSys runtime folder">>;
using RuntimeName =
    cli::Option<std::string, cli::Names<"--runtime">, cli::Description<"Registered runtime folder name">>;
using AppArguments = cli::Rest<std::string, "arguments", cli::AfterSeparator>;
} // namespace app
namespace runtime {
using Folder = cli::Positional<std::filesystem::path, "folder", cli::Description<"WinAndSys runtime folder">>;
using OptionalFolder = cli::Positional<std::filesystem::path, "folder", cli::Optional,
                                       cli::Description<"Registered WinAndSys runtime folder">>;
using Clear = cli::Flag<cli::Names<"--clear">, cli::Description<"Clear the default runtime preference">>;
} // namespace runtime
namespace service {
using Runtime = cli::Option<std::filesystem::path, cli::Names<"--runtime">,
                            cli::Description<"WinAndSys installation or bin directory">>;
using File = cli::Positional<std::filesystem::path, "file", cli::Description<"Trusted service executable">>;
using Name =
    cli::Option<std::string, cli::Names<"--name">, cli::Description<"Service name (defaults to executable stem)">>;
using Manual = cli::Flag<cli::Names<"--manual">, cli::Description<"Leave disabled until explicitly started">>;
using ServiceName = cli::Positional<std::string, "name", cli::Description<"Runtime service name">>;
} // namespace service
} // namespace winand::args
