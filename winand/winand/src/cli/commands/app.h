#pragma once

#include "cli/args.h"
#include "internal/commands.h"

namespace winand::commands::schema::app {
namespace a = winand::args;
namespace cli = winand::cli;
using Build = cli::Command<"build",
                           [](a::global::Json json, a::app::File file, a::app::Packages packages, a::app::Output output,
                              a::app::Directory directory, a::app::NoScan no_scan) -> int {
                               cli::JsonMode() = json.value;
                               return winand::commands::AppBuild(file.value, packages.value, output.value,
                                                                 directory.value, no_scan.value);
                           },
                           "Build a Windows EXE containing the original packages">;
using Install =
    cli::Command<"install",
                 [](a::global::Json json, a::app::File file, a::app::Packages packages, a::app::Output output,
                    a::app::Directory directory, a::app::NoScan no_scan, a::app::System system) -> int {
                     cli::JsonMode() = json.value;
                     return winand::commands::AppInstall(file.value, packages.value, output.value, directory.value,
                                                         no_scan.value, system.value);
                 },
                 "Build and install a packaged app">;
using Run =
    cli::Command<"run",
                 [](a::global::Json json, a::app::File file, a::app::Packages packages, a::app::RuntimeFolder folder,
                    a::app::RuntimeName runtime, a::app::AppArguments arguments) -> int {
                     cli::JsonMode() = json.value;
                     return winand::commands::AppRun(file.value, packages.value, folder.value, runtime.value,
                                                     arguments.value);
                 },
                 "Launch package files without building an EXE">;
using List = cli::Command<cli::names<"list", "lists">,
                          [](a::global::Json json) -> int {
                              cli::JsonMode() = json.value;
                              return winand::commands::AppList();
                          },
                          "List installed WinAnd apps">;
using Inspect =
    cli::Command<"inspect",
                 [](a::global::Json json, a::app::Target target, a::app::User user, a::app::ScopeSystem system) -> int {
                     cli::JsonMode() = json.value;
                     return winand::commands::AppInspect(target.value, user.value, system.value);
                 },
                 "Inspect an installed app, packaged EXE, or package file">;
using Uninstall =
    cli::Command<cli::names<"uninstall", "remove">,
                 [](a::global::Json json, a::app::Target target, a::app::User user, a::app::ScopeSystem system) -> int {
                     cli::JsonMode() = json.value;
                     return winand::commands::AppUninstall(target.value, user.value, system.value);
                 },
                 "Remove an installed app and its Windows registrations">;
using ClearStorage =
    cli::Command<"storage",
                 [](a::global::Json json, a::app::Target target, a::app::User user, a::app::ScopeSystem system) -> int {
                     cli::JsonMode() = json.value;
                     return winand::commands::AppClear(target.value, user.value, system.value, false);
                 },
                 "Remove the app's private data for the current user">;
using ClearCacheInGroup =
    cli::Command<"cache",
                 [](a::global::Json json, a::app::Target target, a::app::User user, a::app::ScopeSystem system) -> int {
                     cli::JsonMode() = json.value;
                     return winand::commands::AppClear(target.value, user.value, system.value, true);
                 },
                 "Remove cache and code cache">;
using Clear = cli::Group<"clear", ClearStorage, ClearCacheInGroup>;
using ClearData =
    cli::Command<"clear-data",
                 [](a::global::Json json, a::app::Target target, a::app::User user, a::app::ScopeSystem system) -> int {
                     cli::JsonMode() = json.value;
                     return winand::commands::AppClear(target.value, user.value, system.value, false);
                 },
                 "Remove the app's private data for the current user">;
using ClearCache =
    cli::Command<"clear-cache",
                 [](a::global::Json json, a::app::Target target, a::app::User user, a::app::ScopeSystem system) -> int {
                     cli::JsonMode() = json.value;
                     return winand::commands::AppClear(target.value, user.value, system.value, true);
                 },
                 "Remove cache and code cache">;
using Update =
    cli::Command<"update",
                 [](a::global::Json json, a::app::Target target, a::app::User user, a::app::ScopeSystem system) -> int {
                     cli::JsonMode() = json.value;
                     return winand::commands::AppUpdate(target.value, user.value, system.value);
                 },
                 "Replace an existing WinAnd app's stub">;
using Group = cli::Group<"app", Build, Install, Run, List, Inspect, Uninstall, Clear, ClearData, ClearCache, Update>;
} // namespace winand::commands::schema::app
