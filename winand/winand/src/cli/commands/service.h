#pragma once

#include "cli/cli.h"
#include "internal/commands.h"

#include <filesystem>
#include <string>

namespace winand::commands::schema::service {
namespace cli = winand::cli;

namespace parameters {
using Runtime = cli::Option<std::filesystem::path, cli::Names<"--runtime">,
	cli::Description<"WinAndSys installation or bin directory">>;
using File = cli::Positional<std::filesystem::path, "file",
	cli::Description<"Trusted service executable">>;
using Name = cli::Option<std::string, cli::Names<"--name">,
	cli::Description<"Service name (defaults to executable stem)">>;
using Manual = cli::Flag<cli::Names<"--manual">,
	cli::Description<"Leave disabled until explicitly started">>;
using ServiceName = cli::Positional<std::string, "name",
	cli::Description<"Runtime service name">>;
}

using Add = cli::Command<
	"add",
	[](parameters::Runtime runtime, parameters::File file, parameters::Name name,
		parameters::Manual manual, cli::Output& output) -> int {
		return winand::commands::ServiceAddAction(
			runtime.value, file.value, name.value, manual.value, output);
	},
	"Register a trusted executable with the selected runtime">;

using List = cli::Command<
	"list",
	[](parameters::Runtime runtime, cli::Output& output) -> int {
		return winand::commands::ServiceListAction(runtime.value, output);
	},
	"List services for the selected runtime">;

#define WINAND_SERVICE_COMMAND(type_, name_, help_) \
	using type_ = cli::Command< \
		name_, \
		[](parameters::Runtime runtime, parameters::ServiceName service_name, cli::Output& output) -> int { \
			return winand::commands::ServiceAction(name_, runtime.value, service_name.value, output); \
		}, \
		help_>;

WINAND_SERVICE_COMMAND(Start, "start", "Start a runtime service")
WINAND_SERVICE_COMMAND(Stop, "stop", "Stop a runtime service")
WINAND_SERVICE_COMMAND(Restart, "restart", "Restart a runtime service")
WINAND_SERVICE_COMMAND(Status, "status", "Show runtime service status")
WINAND_SERVICE_COMMAND(Remove, "remove", "Remove a runtime service")

#undef WINAND_SERVICE_COMMAND

using Group = cli::Group<"service", Add, List, Start, Stop, Restart, Status, Remove>;

} // namespace winand::commands::schema::service

namespace winand::cli {
template<>
struct GroupHelpDescription<winand::commands::schema::service::Group> {
	static constexpr std::string_view value = "Inspect and manage services in a runtime";
};
} // namespace winand::cli
