#pragma once

#include "cli/cli.h"
#include "internal/commands.h"

#include <filesystem>

namespace winand::commands::schema::runtime {
namespace cli = winand::cli;

namespace parameters {
using Folder = cli::Positional<std::filesystem::path, "folder",
	cli::Description<"WinAndSys runtime folder">>;
using OptionalFolder = cli::Positional<std::filesystem::path, "folder", cli::Optional,
	cli::Description<"Registered WinAndSys runtime folder">>;
using Clear = cli::Flag<cli::Names<"--clear">,
	cli::Description<"Clear the default runtime preference">>;
}

using List = cli::Command<
	"list",
	[](cli::Output& output) -> int {
		return winand::commands::RuntimeListAction(output);
	},
	"List registered WinAndSys runtimes">;

using Add = cli::Command<
	"add",
	[](parameters::Folder folder, cli::Output& output) -> int {
		return winand::commands::RuntimeAddAction(folder.value, output);
	},
	"Register an existing WinAndSys installation">;

using Remove = cli::Command<
	"remove",
	[](parameters::Folder folder, cli::Output& output) -> int {
		return winand::commands::RuntimeRemoveAction(folder.value, output);
	},
	"Unregister a WinAndSys installation">;

using Default = cli::Command<
	"default",
	[](parameters::OptionalFolder folder, parameters::Clear clear, cli::Output& output) -> int {
		return winand::commands::RuntimeDefaultAction(folder.value, clear.value, output);
	},
	"Set or clear the default WinAndSys runtime">;

namespace graphics_parameters {
using Runtime = cli::Option<std::filesystem::path, cli::Names<"--runtime">,
	cli::Description<"WinAndSys installation or bin directory">>;
using Mode = cli::Positional<std::string, "mode",
	cli::Description<"Graphics mode: auto, gpu, or software">>;
}

using Graphics = cli::Command<
	"graphics",
	[](graphics_parameters::Runtime runtime, graphics_parameters::Mode mode,
		cli::Output& output) -> int {
		return winand::commands::RuntimeGraphicsAction(
			runtime.value, mode.value, output);
	},
	"Select GPU rendering or the software fallback for a runtime">;

using Group = cli::Group<"runtime", List, Add, Remove, Default, Graphics>;

} // namespace winand::commands::schema::runtime

namespace winand::cli {
template<>
struct GroupHelpDescription<winand::commands::schema::runtime::Group> {
	static constexpr std::string_view value = "Manage WinAndSys runtime installations";
};
} // namespace winand::cli
