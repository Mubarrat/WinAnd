#pragma once

#include "cli/args.h"
#include "internal/commands.h"

namespace winand::commands::schema::runtime {
namespace a = winand::args;
namespace cli = winand::cli;
using List = cli::Command<"list",
                          [](a::global::Json json) -> int {
                              cli::JsonMode() = json.value;
                              return winand::commands::RuntimeListAction();
                          },
                          "List registered WinAndSys runtimes">;
using Add = cli::Command<"add",
                         [](a::global::Json json, a::runtime::Folder folder) -> int {
                             cli::JsonMode() = json.value;
                             return winand::commands::RuntimeAddAction(folder.value);
                         },
                         "Register an existing WinAndSys installation">;
using Remove = cli::Command<"remove",
                            [](a::global::Json json, a::runtime::Folder folder) -> int {
                                cli::JsonMode() = json.value;
                                return winand::commands::RuntimeRemoveAction(folder.value);
                            },
                            "Unregister a WinAndSys installation">;
using Default =
    cli::Command<"default",
                 [](a::global::Json json, a::runtime::OptionalFolder folder, a::runtime::Clear clear) -> int {
                     cli::JsonMode() = json.value;
                     return winand::commands::RuntimeDefaultAction(folder.value, clear.value);
                 },
                 "Set or clear the default WinAndSys runtime">;
using Group = cli::Group<"runtime", List, Add, Remove, Default>;
} // namespace winand::commands::schema::runtime
