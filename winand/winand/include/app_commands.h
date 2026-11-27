#pragma once

#include "CLI11.hpp"

namespace winand::cli {

void AddAppCommands(CLI::App& app, std::vector<std::string> forwarded);

} // namespace winand::cli
