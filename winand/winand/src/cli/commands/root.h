#pragma once

#include "cli/commands/app.h"
#include "cli/commands/doctor.h"
#include "cli/commands/runtime.h"
#include "cli/commands/service.h"

namespace winand::commands::schema {
namespace cli = winand::cli;
using Root = cli::Group<"winand", app::Group, app::Build, app::Install, app::Run, app::Inspect, runtime::Group,
                        doctor::Command, service::Group>;

using JsonFlag = cli::Flag<cli::Names<"--json">,
	cli::Description<"Emit machine-readable JSON output">,
	cli::OneOfGroup<cli::OutputFormatSelection>>;

inline void ConfigureJson(cli::GlobalContext& context, const JsonFlag& parameter) {
	if (parameter.value) context.output.SetFormat(cli::OutputFormat::json);
}

using JsonOption = cli::GlobalOption<JsonFlag, &ConfigureJson, cli::GlobalPhase::configure>;
inline cli::GlobalResult ShowVersion(cli::GlobalContext& context, const cli::VersionFlag& parameter) {
	if (!parameter.value) return cli::GlobalResult::continue_execution;
	if (context.output.Options().format == cli::OutputFormat::json ||
		context.output.Options().format == cli::OutputFormat::jsonl) {
		context.output.Write(winand::Value{winand::Value::Object{{L"version", winand::Value{L"0.1.0"}}}});
	} else {
		context.output.WriteLine("winand 0.1.0");
	}
	return cli::GlobalResult::stop_execution;
}
using WinAndVersionOption = cli::GlobalOption<cli::VersionFlag, &ShowVersion, cli::GlobalPhase::action>;

using Registry = cli::ExtendGlobalOptionsT<
	cli::DefaultGlobalOptions,
	JsonOption,
	WinAndVersionOption>;

} // namespace winand::commands::schema
