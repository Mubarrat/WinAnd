#include "cli/cli.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace cli = winand::cli;

namespace test_cli::args {
constexpr bool is_even(int value) {
	return value % 2 == 0;
}

using Alpha = cli::Flag<cli::Names<"-a">>;
using Beta = cli::Flag<cli::Names<"-b">>;
using Charlie = cli::Flag<cli::Names<"-c">>;
using Number = cli::Option<int,
	cli::Names<"--number", "-n">,
	cli::DefaultValue<3>,
	cli::Range<1, 10>>;
using Mode = cli::Option<std::string,
	cli::Names<"--mode">,
	cli::DefaultValue<cli::FixedString{"text"}>,
	cli::StringChoices<"text", "json">>;
using Tags = cli::Option<std::vector<std::string>,
	cli::Names<"--tag">,
	cli::MinLength<1>,
	cli::MaxLength<16>>;
using Timeout = cli::Option<std::optional<int>, cli::Names<"--timeout">>;
using Even = cli::Option<int,
	cli::Names<"--even">,
	cli::DefaultValue<0>,
	cli::Validate<is_even, "value must be even">>;
using Value = cli::Positional<int, "value">;
}

namespace test_cli::commands {
using namespace test_cli::args;

using Install = cli::Command<
	cli::names<"install", "i", "add">,
	[](Alpha alpha, Beta beta, Charlie charlie, Number number, Mode mode,
	   Tags tags, Timeout timeout, Even even, Value value) -> int {
		const bool tags_valid = tags.value.empty() ||
			(tags.value.size() == 2 && tags.value[0] == "alpha" && tags.value[1] == "beta");
		const bool timeout_valid = !timeout.value || *timeout.value == 30;
		const bool even_valid = even.value % 2 == 0;
		return alpha.value && beta.value && charlie.value &&
			(number.value == 7) && (mode.value == "text" || mode.value == "json") &&
			tags_valid && timeout_valid && even_valid && value.value == -5 ? 0 : 10;
	},
	"Exercise clustered short flags and numeric positionals">;

using Info = cli::Command<
	"info",
	[](Alpha alpha, Beta beta, Charlie charlie, Number number, Mode mode,
	   Tags tags, Timeout timeout, Even even) -> int {
		(void)alpha;
		(void)beta;
		(void)charlie;
		(void)number;
		(void)mode;
		(void)tags;
		(void)timeout;
		(void)even;
		return 0;
	},
	"Show test information">;

using Root = cli::Group<"testcli", Install, Info>;
using AliasedGroup = cli::Group<cli::names<"commands", "cmd", "c">, Install, Info>;
using AliasedRoot = cli::Group<"testcli", AliasedGroup>;
}

namespace completion_test {
inline std::vector<std::string> complete_devices(const cli::CompletionContext& context) {
	if (context.command_path != "completion" && context.command_path != "completion install") {
		return {};
	}
	return { "emulator-5554", "pixel-8-api-35", "usb-device-01" };
}

inline std::vector<std::string> complete_packages(const cli::CompletionContext& context) {
	if (context.parameter != "package") {
		return {};
	}
	return { "com.example.app", "com.example.tools" };
}

inline std::vector<std::string> complete_extra_files(const cli::CompletionContext& context) {
	if (context.parameter != "extra") {
		return {};
	}
	return { "keep-data", "replace-existing", "verify" };
}

using Device = cli::Option<std::string,
	cli::Names<"--device", "-d">,
	cli::CompleteWith<&complete_devices>>;
using Package = cli::Positional<std::string, "package",
	cli::CompleteWith<&complete_packages>>;
using Extra = cli::Rest<std::string, "extra",
	cli::CompleteWith<&complete_extra_files>>;
using Install = cli::Command<
	cli::names<"install", "i">,
	[](Device, Package, Extra) -> int { return 0; }>;
using Root = cli::Group<"completion", Install>;
}

namespace separator_test {
using Extra = cli::Rest<std::string, "arguments", cli::AfterSeparator>;
using Run = cli::Command<"run", [](Extra extra) -> int {
	return extra.value == std::vector<std::string>{"--", "--guest"} ? 0 : 9;
}>;
using Root = cli::Group<"separator", Run>;
}

namespace fs_test {
using RequiredFile = cli::Option<std::filesystem::path,
	cli::Names<"--file">,
	cli::Required,
	cli::File>;
using CheckFile = cli::Command<
	"check-file",
	[](RequiredFile file) -> int {
		return std::filesystem::is_regular_file(file.value) ? 0 : 5;
	}>;
using Root = cli::Group<"fs-test", CheckFile>;
}

static_assert(cli::contains_v<test_cli::args::Alpha,
	test_cli::commands::Root::promoted_parameters>);
static_assert(cli::contains_v<test_cli::args::Number,
	test_cli::commands::Root::before_subcommand_parameters>);
static_assert(!cli::contains_v<test_cli::args::Value,
	test_cli::commands::Root::promoted_parameters>);

namespace {
void check(bool condition) {
	if (!condition) {
		std::abort();
	}
}
}

int main() {
	{
		const std::vector<std::string_view> arguments {
			"i", "-abc", "-n7", "-5"
		};
		check(cli::RunArguments<test_cli::commands::Root>(arguments) == 0);
	}

	{
		const std::vector<std::string_view> arguments {
			"c", "i", "-abc", "-n7", "-5"
		};
		check(cli::RunArguments<test_cli::commands::AliasedRoot>(arguments) == 0);
	}

	{
		const std::vector<std::string_view> arguments {
			"-abc", "-n7", "install", "-5"
		};
		check(cli::RunArguments<test_cli::commands::Root>(arguments) == 0);
	}

	{
		const std::vector<std::string_view> arguments {
			"install", "-abcn7", "-5"
		};
		check(cli::RunArguments<test_cli::commands::Root>(arguments) == 0);
	}

	{
		const std::vector<std::string_view> arguments {
			"install", "-abc", "-n", "7", "-5"
		};
		check(cli::RunArguments<test_cli::commands::Root>(arguments) == 0);
	}

	{
		const std::vector<std::string_view> arguments { "instal" };
		std::ostringstream output;
		std::ostringstream error;
		check(cli::RunArguments<test_cli::commands::Root>(arguments, output, error) == 2);
		check(error.str().find("Did you mean 'install'?") != std::string::npos);
		check(error.str().find("Usage: testcli [shared parameters]") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments { "__complete", "0", "" };
		std::ostringstream output;
		check(cli::RunArguments<test_cli::commands::Root>(arguments, output) == 0);
		check(output.str().find("install\n") != std::string::npos);
		check(output.str().find("i\n") != std::string::npos);
		check(output.str().find("--number\n") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"--tag", "alpha", "--tag", "beta", "--timeout", "30",
			"-abc", "-n7", "install", "-5"
		};
		check(cli::RunArguments<test_cli::commands::Root>(arguments) == 0);
	}

	{
		const std::vector<std::string_view> arguments {
			"install", "-abc", "-n7", "--even", "3", "-5"
		};
		std::ostringstream output;
		std::ostringstream error;
		check(cli::RunArguments<test_cli::commands::Root>(arguments, output, error) == 2);
		check(error.str().find("value must be even") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"install", "-abc", "-n7", "--mode", "xml", "-5"
		};
		std::ostringstream output;
		std::ostringstream error;
		check(cli::RunArguments<test_cli::commands::Root>(arguments, output, error) == 2);
		check(error.str().find("value is not one of the permitted choices") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"install", "--mdoe", "text", "-abc", "-n7", "-5"
		};
		std::ostringstream output;
		std::ostringstream error;
		check(cli::RunArguments<test_cli::commands::Root>(arguments, output, error) == 2);
		check(error.str().find("Did you mean '--mode'?") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"__complete", "1", "install", "--m"
		};
		std::ostringstream output;
		check(cli::RunArguments<test_cli::commands::Root>(arguments, output) == 0);
		check(output.str().find("--mode\n") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"__complete", "1", "--mode", ""
		};
		std::ostringstream output;
		check(cli::RunArguments<test_cli::commands::Root>(arguments, output) == 0);
		check(output.str().empty());
	}

	{
		const std::vector<std::string_view> arguments {
			"__complete", "2", "install", "--device", "emu"
		};
		std::ostringstream output;
		check(cli::RunArguments<completion_test::Root>(arguments, output) == 0);
		check(output.str().find("emulator-5554\n") != std::string::npos);
		check(output.str().find("pixel-8-api-35\n") == std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"__complete", "1", "--device", "emu"
		};
		std::ostringstream output;
		check(cli::RunArguments<completion_test::Root>(arguments, output) == 0);
		check(output.str().find("emulator-5554\n") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"__complete", "1", "install", "--device=emu"
		};
		std::ostringstream output;
		check(cli::RunArguments<completion_test::Root>(arguments, output) == 0);
		check(output.str().find("--device=emulator-5554\n") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"__complete", "1", "install", "-d=emu"
		};
		std::ostringstream output;
		check(cli::RunArguments<completion_test::Root>(arguments, output) == 0);
		check(output.str().find("-d=emulator-5554\n") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"__complete", "1", "install", "-demu"
		};
		std::ostringstream output;
		check(cli::RunArguments<completion_test::Root>(arguments, output) == 0);
		check(output.str().find("-demulator-5554\n") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"__complete", "1", "install", "com.example"
		};
		std::ostringstream output;
		check(cli::RunArguments<completion_test::Root>(arguments, output) == 0);
		check(output.str().find("com.example.app\n") != std::string::npos);
		check(output.str().find("com.example.tools\n") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"__complete", "2", "i", "com.example.app", "ver"
		};
		std::ostringstream output;
		check(cli::RunArguments<completion_test::Root>(arguments, output) == 0);
		check(output.str().find("verify\n") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments { "__completion-script", "bash" };
		std::ostringstream output;
		check(cli::RunArguments<test_cli::commands::Root>(arguments, output) == 0);
		check(output.str().find("complete -o default") != std::string::npos);
		check(output.str().find("__complete") != std::string::npos);
	}

	{
		const auto file = std::filesystem::temp_directory_path() / "winand_cli_validation.tmp";
		{
			std::ofstream stream(file);
			stream << "test";
		}
		const auto file_utf8 = file.u8string();
		const std::string file_argument(
			reinterpret_cast<const char*>(file_utf8.data()), file_utf8.size());
		const std::vector<std::string_view> arguments {
			"check-file", "--file", file_argument
		};
		check(cli::RunArguments<fs_test::Root>(arguments) == 0);
		std::filesystem::remove(file);
	}

	{
		const std::vector<std::string_view> arguments { "check-file" };
		std::ostringstream output;
		std::ostringstream error;
		check(cli::RunArguments<fs_test::Root>(arguments, output, error) == 2);
		check(error.str().find("required parameter '--file' is missing") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments { "run", "--", "--", "--guest" };
		check(cli::RunArguments<separator_test::Root>(arguments) == 0);
	}

	{
		const std::vector<std::string_view> arguments { "run", "--guest" };
		std::ostringstream error;
		check(cli::RunArguments<separator_test::Root>(arguments, std::cout, error) == 2);
		const auto error_text = error.str();
		check(!error_text.empty());
	}

	return 0;
}
