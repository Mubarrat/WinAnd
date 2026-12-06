#pragma once

#include "stub/runtime_command.h"

#include <filesystem>

namespace winand::cli {
stub::RuntimeCatalog RegisteredRuntimes();
void SetDefaultRuntime(const std::filesystem::path &folder);
} // namespace winand::cli
