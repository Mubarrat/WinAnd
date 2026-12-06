#include "cli/cli.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <streambuf>
#include <string>
#include <stdexcept>
#include <thread>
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
	cli::Range<1, 10>,
	cli::Description<"Number used by the test command">>;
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

namespace output_test {
using Show = cli::Command<"show", [](cli::Output& output) {
	output.Write(42);
}>;
using Root = cli::Group<"output-test", Show>;
using JsonFlag = cli::Flag<cli::Names<"--json">,
	cli::OneOfGroup<cli::OutputFormatSelection>>;
inline void ConfigureJson(cli::GlobalContext& context, const JsonFlag& parameter) {
	if (parameter.value) context.output.SetFormat(cli::OutputFormat::json);
}
using JsonOption = cli::GlobalOption<JsonFlag, &ConfigureJson, cli::GlobalPhase::configure>;
using VersionRegistry = cli::ExtendGlobalOptionsT<
	cli::DefaultGlobalOptions,
	cli::VersionOption<"test-version">,
	JsonOption>;
using JsonRegistry = cli::ExtendGlobalOptionsT<cli::DefaultGlobalOptions, JsonOption>;
}

namespace one_of_test {
struct ScopeSelection {};
using User = cli::Flag<cli::Names<"--user">, cli::OneOfGroup<ScopeSelection>>;
using System = cli::Flag<cli::Names<"--system">, cli::OneOfGroup<ScopeSelection>>;
using Select = cli::Command<"select", [](User, System) -> int { return 0; }>;
using Root = cli::Group<"one-of", Select>;
}

namespace {
class FailedOutputBuffer final : public std::streambuf {
protected:
	std::streamsize xsputn(const char*, std::streamsize) override { return 0; }
	int_type overflow(int_type) override { return traits_type::eof(); }
};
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
		check(output.str().find("Usage: testcli [shared parameters]") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments { "missing" };
		std::ostringstream output;
		std::ostringstream error;
		cli::OutputOptions settings;
		settings.color = cli::ColorMode::always;
		check(cli::RunArguments<test_cli::commands::Root>(arguments, output, error, settings) == 2);
		check(error.str() == "\x1b[31merror: unknown command 'missing'\x1b[0m\n");
		check(output.str().find("Usage: testcli [shared parameters]") != std::string::npos);
		check(output.str().find("\x1b[31m") == std::string::npos);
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
	{
		const auto converted = cli::ToValue<std::int64_t>::Convert(42);
		check(std::get<double>(converted.data) == 42.0);

		const auto precise_integer = cli::ToValue<std::int64_t>::Convert(INT64_C(9007199254740993));
		check(std::get<std::wstring>(precise_integer.data) == L"9007199254740993");
	}

	{
		cli::Localization localization;
		localization.AddCatalog("en-US", {
			{ "greeting", "Hello {name}" }
		});
		localization.AddCatalog("fr", {
			{ "greeting", "Bonjour {name}" },
			{ "only.french", "Disponible" }
		});
		localization.SetLocale("fr_CA");
		check(localization.Locale() == "fr-CA");
		check(localization.Format("greeting", { cli::Arg("name", "Sam") }) == "Bonjour Sam");
		check(localization.Translate("only.english") == "only.english");
		localization.SetLocale("zz-ZZ");
		check(localization.Locale() == "en-US");
	}

	{
		std::ostringstream output;
		std::ostringstream diagnostics;
		cli::OutputOptions settings;
		settings.format = cli::OutputFormat::json;
		{
			cli::Output session(output, diagnostics, settings);
			session.Write(7);
			session.Finish();
		}
		check(output.str() == "7\n");
		check(diagnostics.str().empty());
	}

	{
		std::ostringstream output;
		std::ostringstream diagnostics;
		cli::OutputOptions settings;
		settings.format = cli::OutputFormat::jsonl;
		cli::Output session(output, diagnostics, settings);
		auto lease = session.KeepAlive();
		std::thread producer([&session, lease = std::move(lease)]() mutable {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
			session.WriteRecord(9);
		});
		session.Finish();
		producer.join();
		check(output.str() == "9\n");
		session.WriteRecord(10);
		check(output.str() == "9\n");
	}

	{
		std::ostringstream output;
		std::ostringstream diagnostics;
		cli::OutputOptions settings;
		settings.format = cli::OutputFormat::json;
		{
			cli::Output session(output, diagnostics, settings);
			session.WriteRecord(1);
			session.WriteRecord(2);
			session.Finish();
		}
		check(output.str() == "[1,2]\n");
	}

	{
		std::ostringstream output;
		std::ostringstream diagnostics;
		cli::OutputOptions settings;
		settings.format = cli::OutputFormat::jsonl;
		{
			cli::Output session(output, diagnostics, settings);
			std::thread first([&session] {
				for (int value = 0; value < 200; ++value) {
					session.WriteRecord(value);
				}
			});
			std::thread second([&session] {
				for (int value = 200; value < 400; ++value) {
					session.WriteRecord(value);
				}
			});
			first.join();
			second.join();
			session.Finish();
		}
		const auto output_text = output.str();
		check(std::count(output_text.begin(), output_text.end(), '\n') == 400);
		check(diagnostics.str().empty());
	}

	{
		std::ostringstream output;
		std::ostringstream diagnostics;
		cli::OutputOptions settings;
		settings.format = cli::OutputFormat::json;
		cli::Output session(output, diagnostics, settings);
		session.Write(5);
		session.Warning("visible warning");
		session.Finish();
		check(output.str() == "5\n");
		check(diagnostics.str().find("visible warning") != std::string::npos);
	}

	{
		std::ostringstream output;
		std::ostringstream diagnostics;
		cli::OutputOptions settings;
		settings.color = cli::ColorMode::always;
		cli::Output session(output, diagnostics, settings);
		session.Error("failure\n");
		session.Status("ready");
		session.Finish();
		check(diagnostics.str() == "\x1b[31merror: failure\x1b[0m\nready\n");
	}

	{
		std::ostringstream output;
		std::ostringstream diagnostics;
		cli::Output session(output, diagnostics);
		{
			auto progress = session.BeginProgress("indexing", 2);
			progress.Advance();
			progress.Advance();
		}
		session.Finish();
		check(diagnostics.str().find("indexing...\n") != std::string::npos);
		check(diagnostics.str().find("indexing... done\n") != std::string::npos);
	}

	{
		std::ostringstream output;
		std::ostringstream diagnostics;
		cli::Output session(output, diagnostics);
		auto lease = session.KeepAlive();
		const auto cancellation = lease.Token();
		session.Cancel();
		check(cancellation.IsCancellationRequested());
		session.Finish();
		session.WriteText("after close");
		check(output.str().empty());
	}

	{
		FailedOutputBuffer buffer;
		std::ostream output(&buffer);
		std::ostringstream diagnostics;
		cli::Output session(output, diagnostics);
		session.WriteLine("pipe");
		session.Finish();
		check(session.ExitCode() != 0);
	}

	{
		const std::vector<std::string_view> arguments { "show", "--format=json" };
		std::ostringstream output;
		std::ostringstream diagnostics;
		check(cli::RunArguments<output_test::Root>(arguments, output, diagnostics) == 0);
		check(output.str() == "42\n");
		check(diagnostics.str().empty());
	}

	{
		const std::vector<std::string_view> arguments { "--version" };
		std::ostringstream output;
		check(cli::RunArguments<output_test::Root, output_test::VersionRegistry>(
			arguments, output) == 0);
		check(output.str() == "test-version\n");
	}

	{
		const std::vector<std::string_view> arguments {
			"show", "--json", "--format", "text"
		};
		std::ostringstream output;
		std::ostringstream diagnostics;
		check(cli::RunArguments<output_test::Root, output_test::JsonRegistry>(
			arguments, output, diagnostics) == 2);
		check(diagnostics.str().find("'--json' cannot be combined with '--format'") != std::string::npos);
		check(output.str().find("42") == std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"show", "--format", "text", "--json"
		};
		std::ostringstream output;
		std::ostringstream diagnostics;
		check(cli::RunArguments<output_test::Root, output_test::JsonRegistry>(
			arguments, output, diagnostics) == 2);
		check(diagnostics.str().find("'--format' cannot be combined with '--json'") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"show", "--quiet", "--verbose"
		};
		std::ostringstream output;
		std::ostringstream diagnostics;
		check(cli::RunArguments<output_test::Root>(arguments, output, diagnostics) == 2);
		check(diagnostics.str().find("'--quiet' cannot be combined with '--verbose'") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"show", "--format", "json", "--format", "text"
		};
		std::ostringstream output;
		std::ostringstream diagnostics;
		check(cli::RunArguments<output_test::Root>(arguments, output, diagnostics) == 2);
		check(diagnostics.str().find("'--format' was specified more than once") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments {
			"select", "--user", "--system"
		};
		std::ostringstream output;
		std::ostringstream diagnostics;
		check(cli::RunArguments<one_of_test::Root>(arguments, output, diagnostics) == 2);
		check(diagnostics.str().find("'--user' cannot be combined with '--system'") != std::string::npos);
	}

	{
		const std::vector<std::string_view> arguments { "show", "--format", "json", "--help" };
		std::ostringstream output;
		std::ostringstream diagnostics;
		check(cli::RunArguments<output_test::Root, output_test::JsonRegistry>(arguments, output, diagnostics) == 0);
		check(output.str().find("\"usage\":") != std::string::npos);
		check(output.str().find("\"parameters\"") != std::string::npos);
		check(output.str().find("Usage:") == std::string::npos);
		const auto text = output.str();
		check(std::count(text.begin(), text.end(), '\n') == 1);
	}

	{
		const std::vector<std::string_view> arguments { "show", "--format", "jsonl", "--help" };
		std::ostringstream output;
		std::ostringstream diagnostics;
		check(cli::RunArguments<output_test::Root>(arguments, output, diagnostics) == 0);
		const auto text = output.str();
		check(text.find("\"parameters\"") != std::string::npos);
		check(std::count(text.begin(), text.end(), '\n') == 1);
	}

	{
		const std::vector<std::string_view> arguments { "show", "-VV" };
		std::ostringstream output;
		std::ostringstream diagnostics;
		check(cli::RunArguments<output_test::Root>(arguments, output, diagnostics) == 0);
		check(output.str() == "42\n");
	}

	{
		const std::vector<std::string_view> arguments { "install", "--help" };
		std::ostringstream output;
		std::ostringstream diagnostics;
		check(cli::RunArguments<test_cli::commands::Root>(arguments, output, diagnostics) == 0);
		const auto text = output.str();
		const auto number_line = text.substr(text.find("--number"), text.find('\n', text.find("--number")) - text.find("--number"));
		check(number_line.find("Number used by the test command") != std::string::npos);
	}

	{
		cli::Table table{
			.title = {},
			.columns = {"Name", "State"},
			.rows = {{"display", "running"}},
			.show_header = true
		};
		std::ostringstream output;
		std::ostringstream diagnostics;
		cli::Output session(output, diagnostics);
		session.Write(table);
		session.Finish();
		check(output.str() == "Name\tState\ndisplay\trunning\n");
	}

	{
		const std::vector<std::string_view> arguments { "-v" };
		std::ostringstream output;
		check(cli::RunArguments<output_test::Root, output_test::VersionRegistry>(
			arguments, output) == 0);
		check(output.str() == "test-version\n");
	}

	{
		const std::vector<std::string_view> arguments { "-V", "show" };
		std::ostringstream output;
		check(cli::RunArguments<output_test::Root>(arguments, output) == 0);
		check(output.str() == "42\n");
	}

	{
		check(cli::detail::DisplayWidthUtf8("a界e\xCC\x81👩‍💻") == 6);
	}

	{
		std::ostringstream output;
		cli::print_help_rows(output, {
			{ "      --output-format <value>", "Select output format with --format: auto, text, json, or jsonl" }
		}, 48);
		const auto text = output.str();
		check(text.starts_with("      --output-format <value>\n"));
		check(text.find("--form\n") == std::string::npos);
		check(text.find("for\nmat") == std::string::npos);
		check(text.find("format:") != std::string::npos);
		std::size_t line_start = 0;
		while (line_start < text.size()) {
			const auto line_end = text.find('\n', line_start);
			const auto line_length = (line_end == std::string::npos ? text.size() : line_end) - line_start;
			check(line_length <= 48);
			line_start = line_end == std::string::npos ? text.size() : line_end + 1;
		}
	}

	return 0;
}
