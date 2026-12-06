#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace winand::commands {
int AppBuild(const std::filesystem::path &, const std::vector<std::filesystem::path> &, const std::filesystem::path &,
             const std::filesystem::path &, bool);
int AppInstall(const std::filesystem::path &, const std::vector<std::filesystem::path> &, const std::filesystem::path &,
               const std::filesystem::path &, bool, bool);
int AppRun(const std::filesystem::path &, const std::vector<std::filesystem::path> &, const std::filesystem::path &,
           const std::string &, const std::vector<std::string> &);
int AppList();
int AppInspect(const std::string &, bool, bool);
int AppUninstall(const std::string &, bool, bool);
int AppClear(const std::string &, bool, bool, bool);
int AppUpdate(const std::string &, bool, bool);
int RuntimeListAction();
int RuntimeAddAction(const std::filesystem::path &);
int RuntimeRemoveAction(const std::filesystem::path &);
int RuntimeDefaultAction(const std::filesystem::path &, bool);
int DoctorAction(const std::filesystem::path &);
int ServiceAddAction(const std::filesystem::path &, const std::filesystem::path &, const std::string &, bool);
int ServiceListAction(const std::filesystem::path &);
int ServiceAction(const std::string &, const std::filesystem::path &, const std::string &);
} // namespace winand::commands
