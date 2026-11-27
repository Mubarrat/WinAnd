#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace winand::stub {

struct ConfigPaths;
struct RuntimeCatalog;

struct RuntimeSelection {
    std::filesystem::path folder;
    bool registered = false;
};

enum class RememberAction { Cancel, Once, WorkingDirectory, ExecutableDirectory, Default };

std::optional<RuntimeSelection> ChooseRuntime(const std::filesystem::path& exe,
                                              const std::wstring& title, const std::wstring& reason,
                                              const ConfigPaths& paths, const RuntimeCatalog& catalog);
RememberAction RememberRuntime(const std::filesystem::path& exe,
                               const std::wstring& title, const ConfigPaths& paths,
                               const RuntimeSelection& selection, const std::wstring& error);

} // namespace winand::stub
