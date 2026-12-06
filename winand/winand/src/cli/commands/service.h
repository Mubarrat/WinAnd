#pragma once

#include "cli/args.h"
#include "internal/commands.h"

namespace winand::commands::schema::service {
namespace a = winand::args;
namespace cli = winand::cli;
using Add =
    cli::Command<"add",
                 [](a::global::Json json, a::service::Runtime runtime, a::service::File file, a::service::Name name,
                    a::service::Manual manual) -> int {
                     cli::JsonMode() = json.value;
                     return winand::commands::ServiceAddAction(runtime.value, file.value, name.value, manual.value);
                 },
                 "Register a trusted executable with the selected runtime">;
using List = cli::Command<"list",
                          [](a::global::Json json, a::service::Runtime runtime) -> int {
                              cli::JsonMode() = json.value;
                              return winand::commands::ServiceListAction(runtime.value);
                          },
                          "List services for the selected runtime">;
#define WINAND_SERVICE_COMMAND(type_, name_, help_)                                                                    \
    using type_ = cli::Command<name_,                                                                                  \
                               [](a::global::Json json, a::service::Runtime runtime,                                   \
                                  a::service::ServiceName service_name) -> int {                                       \
                                   cli::JsonMode() = json.value;                                                       \
                                   return winand::commands::ServiceAction(name_, runtime.value, service_name.value);   \
                               },                                                                                      \
                               help_>;
WINAND_SERVICE_COMMAND(Start, "start", "Start a runtime service")
WINAND_SERVICE_COMMAND(Stop, "stop", "Stop a runtime service")
WINAND_SERVICE_COMMAND(Restart, "restart", "Restart a runtime service")
WINAND_SERVICE_COMMAND(Status, "status", "Show runtime service status")
WINAND_SERVICE_COMMAND(Remove, "remove", "Remove a runtime service")
#undef WINAND_SERVICE_COMMAND
using Group = cli::Group<"service", Add, List, Start, Stop, Restart, Status, Remove>;
} // namespace winand::commands::schema::service
