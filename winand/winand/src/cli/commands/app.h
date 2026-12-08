#pragma once

#include "cli/cli.h"
#include "internal/commands.h"

#include <filesystem>
#include <string>
#include <vector>

namespace winand::commands::schema::app {

namespace parameters {
namespace cli = winand::cli;

struct InstallScopeSelection {};
struct RuntimeSelection {};

using File = cli::Positional<std::filesystem::path, "file", cli::Description<"Primary APK/package file">>;
using Packages = cli::Option<std::vector<std::filesystem::path>, cli::Names<"--package">,
	cli::Description<"Additional split package file (repeatable)">>;
using Output = cli::Option<std::filesystem::path, cli::Names<"-o", "--o", "--out", "--output">,
	cli::Description<"Exact output executable path">>;
using Directory = cli::Option<std::filesystem::path,
	cli::Names<"-d", "--dir", "--o-dir", "--out-dir", "--output-dir">,
	cli::Description<"Output directory">>;
using NoScan = cli::Flag<cli::Names<"--no-scan">,
	cli::Description<"Skip ZIP expansion thresholds for trusted packages">>;
using System = cli::Flag<cli::Names<"--system">,
	cli::Description<"Install for all users (requires administrator privileges)">>;
using Target = cli::Positional<std::string, "target",
	cli::Description<"Installed app ID, package name, or executable path">>;
using User = cli::Flag<cli::Names<"--user">,
	cli::Description<"Use the per-user installation">,
	cli::OneOfGroup<InstallScopeSelection>>;
using ScopeSystem = cli::Flag<cli::Names<"--system">,
	cli::Description<"Use the system-wide installation">,
	cli::OneOfGroup<InstallScopeSelection>>;
using RuntimeFolder = cli::Option<std::filesystem::path, cli::Names<"--winandsys">,
	cli::Description<"WinAndSys runtime folder">,
	cli::OneOfGroup<RuntimeSelection>>;
using RuntimeName = cli::Option<std::string, cli::Names<"--runtime">,
	cli::Description<"Registered runtime folder name">,
	cli::OneOfGroup<RuntimeSelection>>;
using ConfigFile = cli::Option<std::filesystem::path, cli::Names<"--config">,
	cli::Description<"Use this existing per-app JSONC config file">>;
using AppArguments = cli::Rest<std::string, "arguments", cli::AfterSeparator>;
}

using Build = winand::cli::Command<
	"build",
	[](parameters::File file,
		parameters::Packages packages,
		parameters::Output output_path,
		parameters::Directory directory,
		parameters::NoScan no_scan,
		winand::cli::Output& output) -> int {
		return winand::commands::AppBuild(
			file.value,
			packages.value,
			output_path.value,
			directory.value,
			no_scan.value,
			output);
	},
	"Build a Windows EXE containing the original packages">;

using Install = winand::cli::Command<
	"install",
	[](parameters::File file,
		parameters::Packages packages,
		parameters::Output output_path,
		parameters::Directory directory,
		parameters::NoScan no_scan,
		parameters::System system,
		winand::cli::Output& output) -> int {
		return winand::commands::AppInstall(
			file.value,
			packages.value,
			output_path.value,
			directory.value,
			no_scan.value,
			system.value,
			output);
	},
	"Build and install a packaged app">;

using Run = winand::cli::Command<
	"run",
	[](parameters::File file,
		parameters::Packages packages,
		parameters::RuntimeFolder folder,
		parameters::RuntimeName runtime,
		parameters::ConfigFile config,
		parameters::AppArguments arguments,
		winand::cli::Output& output) -> int {
		return winand::commands::AppRun(
			file.value,
			packages.value,
			folder.value,
			runtime.value,
			config.value,
			arguments.value,
			output);
	},
	"Launch package files without building an EXE">;

using List = winand::cli::Command<
	winand::cli::names<"list", "lists">,
	[](winand::cli::Output& output) -> int {
		return winand::commands::AppList(output);
	},
	"List installed WinAnd apps">;

using Inspect = winand::cli::Command<
	"inspect",
	[](parameters::Target target,
		parameters::User user,
		parameters::ScopeSystem system,
		winand::cli::Output& output) -> int {
		return winand::commands::AppInspect(target.value, user.value, system.value, output);
	},
	"Inspect an installed app, packaged EXE, or package file">;

using Uninstall = winand::cli::Command<
	winand::cli::names<"uninstall", "remove">,
	[](parameters::Target target,
		parameters::User user,
		parameters::ScopeSystem system,
		winand::cli::Output& output) -> int {
		return winand::commands::AppUninstall(target.value, user.value, system.value, output);
	},
	"Remove an installed app and its Windows registrations">;

using ClearData = winand::cli::Command<
	"data",
	[](parameters::Target target,
		parameters::User user,
		parameters::ScopeSystem system,
		winand::cli::Output& output) -> int {
		return winand::commands::AppClear(target.value, user.value, system.value, false, output);
	},
	"Remove the app's private data for the current user">;

using ClearCache = winand::cli::Command<
	"cache",
	[](parameters::Target target,
		parameters::User user,
		parameters::ScopeSystem system,
		winand::cli::Output& output) -> int {
		return winand::commands::AppClear(target.value, user.value, system.value, true, output);
	},
	"Remove cache and code cache">;

using Clear = winand::cli::Group<"clear", ClearData, ClearCache>;

using Update = winand::cli::Command<
	"update",
	[](parameters::Target target,
		parameters::User user,
		parameters::ScopeSystem system,
		winand::cli::Output& output) -> int {
		return winand::commands::AppUpdate(target.value, user.value, system.value, output);
	},
	"Replace an existing WinAnd app's stub">;

using Group = winand::cli::Group<
	"app",
	Build,
	Install,
	Run,
	List,
	Inspect,
	Uninstall,
	Clear,
	Update>;

} // namespace winand::commands::schema::app

namespace winand::cli {
template<>
struct GroupHelpDescription<winand::commands::schema::app::Group> {
	static constexpr std::string_view value = "Inspect, package, install, and run Android apps";
};

template<>
struct GroupHelpDescription<winand::commands::schema::app::Clear> {
	static constexpr std::string_view value = "Remove app data or cache";
};
} // namespace winand::cli
