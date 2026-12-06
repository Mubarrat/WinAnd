#pragma once

#include "cli/cli.h"
#include "internal/commands.h"

#include <filesystem>

namespace winand::commands::schema::doctor {
namespace cli = winand::cli;

namespace parameters {
using RuntimeFolder = cli::Option<std::filesystem::path, cli::Names<"--winandsys">,
	cli::Description<"WinAndSys runtime folder">>;
}

using Command = cli::Command<
	"doctor",
	[](parameters::RuntimeFolder runtime, cli::Output& output) -> int {
		return winand::commands::DoctorAction(runtime.value, output);
	},
	"Inspect runtime discovery, architecture, and launch exports">;

} // namespace winand::commands::schema::doctor
