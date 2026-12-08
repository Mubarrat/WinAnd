#pragma once

#include "cli/cli.h"

#include <filesystem>
#include <string>
#include <vector>

namespace winand::commands {

int AppBuild(const std::filesystem::path&, const std::vector<std::filesystem::path>&,
	const std::filesystem::path&, const std::filesystem::path&, bool, winand::cli::Output&);
int AppInstall(const std::filesystem::path&, const std::vector<std::filesystem::path>&,
	const std::filesystem::path&, const std::filesystem::path&, bool, bool, winand::cli::Output&);
int AppRun(const std::filesystem::path&, const std::vector<std::filesystem::path>&,
	const std::filesystem::path&, const std::string&, const std::vector<std::string>&, winand::cli::Output&);
int AppList(winand::cli::Output&);
int AppInspect(const std::string&, bool, bool, winand::cli::Output&);
int AppUninstall(const std::string&, bool, bool, winand::cli::Output&);
int AppClear(const std::string&, bool, bool, bool, winand::cli::Output&);
int AppUpdate(const std::string&, bool, bool, winand::cli::Output&);
int RuntimeListAction(winand::cli::Output&);
int RuntimeAddAction(const std::filesystem::path&, winand::cli::Output&);
int RuntimeRemoveAction(const std::filesystem::path&, winand::cli::Output&);
int RuntimeDefaultAction(const std::filesystem::path&, bool, winand::cli::Output&);
int RuntimeGraphicsAction(const std::filesystem::path&, const std::string&,
	winand::cli::Output&);
int DoctorAction(const std::filesystem::path&, winand::cli::Output&);
int ServiceAddAction(const std::filesystem::path&, const std::filesystem::path&,
	const std::string&, bool, winand::cli::Output&);
int ServiceListAction(const std::filesystem::path&, winand::cli::Output&);
int ServiceAction(const std::string&, const std::filesystem::path&,
	const std::string&, winand::cli::Output&);

} // namespace winand::commands
