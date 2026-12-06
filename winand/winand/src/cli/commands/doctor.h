#pragma once

#include "cli/args.h"
#include "internal/commands.h"

namespace winand::commands::schema::doctor {
namespace a = winand::args;
namespace cli = winand::cli;
using Command = cli::Command<"doctor",
                             [](a::global::Json json, a::app::RuntimeFolder runtime) -> int {
                                 cli::JsonMode() = json.value;
                                 return winand::commands::DoctorAction(runtime.value);
                             },
                             "Inspect runtime discovery, architecture, and launch exports">;
} // namespace winand::commands::schema::doctor
