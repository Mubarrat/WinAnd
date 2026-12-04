#pragma once

#include <span>
#include <string>
#include <vector>

namespace winand::cli {
struct PreparedSyscalls {
    std::vector<char> executable;
    std::vector<char> plan;
};

PreparedSyscalls PrepareApkSyscalls(std::span<const char> image, std::span<const char> package);
std::vector<char> PrepareApkTls(std::span<const char> image);
}
