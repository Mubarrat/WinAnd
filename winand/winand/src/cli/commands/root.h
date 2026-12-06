#pragma once

#include "cli/args.h"
#include "cli/commands/app.h"
#include "cli/commands/doctor.h"
#include "cli/commands/runtime.h"
#include "cli/commands/service.h"

namespace winand::commands::schema {
namespace cli = winand::cli;
using Root = cli::Group<"winand", app::Group, app::Build, app::Install, app::Run, app::Inspect, runtime::Group,
                        doctor::Command, service::Group>;

static_assert(cli::contains_v<winand::args::global::Json, Root::promoted_parameters>);
static_assert(!cli::contains_v<winand::args::app::File, Root::promoted_parameters>);
} // namespace winand::commands::schema
