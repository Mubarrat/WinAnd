#pragma once

#include "CLI11.hpp"
#include "stub/runtime_command.h"

namespace winand::cli {

void AddRuntimeCommands(CLI::App& app);
stub::RuntimeCatalog RegisteredRuntimes();
void SetDefaultRuntime(const std::filesystem::path& folder);

} // namespace winand::cli
