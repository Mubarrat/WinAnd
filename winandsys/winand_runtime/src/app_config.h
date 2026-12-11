#pragma once

#include "value.h"

#include <filesystem>
#include <optional>
#include <cstddef>

namespace winand::runtime {

enum class AppGraphicsMode {
    gpu,
    software,
};

enum class AppOptimizationMode {
    interpreted,
    aot,
};

struct AppOptimization {
    bool aot = false;
    bool jit = false;
};

enum class AppGcCollector {
    cc,
    cmc,
};

AppGraphicsMode GraphicsModeFromAppConfig(const winand::Value& config);
AppOptimizationMode OptimizationModeFromAppConfig(const winand::Value& config);
AppOptimization OptimizationFromAppConfig(const winand::Value& config);
std::optional<std::filesystem::path> AppOatCacheDirectoryFromAppConfig(
    const winand::Value& config);
std::filesystem::path ResolveAppOatCacheDirectory(
    const winand::Value& config, const std::filesystem::path& data_root);
std::optional<std::size_t> ElfWorkerLimitFromAppConfig(const winand::Value& config);
std::optional<std::size_t> ParallelGcThreadCountFromAppConfig(const winand::Value& config);
std::optional<AppGcCollector> GcCollectorFromAppConfig(const winand::Value& config);

} // namespace winand::runtime
