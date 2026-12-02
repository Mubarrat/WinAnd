#pragma once

#include <span>
#include <string>
#include <vector>

namespace winand::cli {
struct PreparedSyscalls {
    std::vector<char> executable;
    std::string manifest;
};

PreparedSyscalls PrepareApkSyscalls(std::span<const char> image, std::span<const char> package);
}
