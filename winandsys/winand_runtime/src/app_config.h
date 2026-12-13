#pragma once

#include "value.h"

#include <filesystem>
#include <optional>
#include <cstddef>
#include <cstdint>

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
    // AOT on by default: a verified app OAT is generated in the background
    // after the first frame on a cache miss and used compiled on later
    // launches, at no startup cost. JIT is opt-in ("jit": true): measured
    // default-on JIT slows cold startup several-fold under emulation
    // (framework init/method compilation through guest-TLS/VEH paths),
    // delaying the first window far beyond the interpreted path.
    bool aot = true;
    bool jit = false;
    bool jit_explicit = false;  // config set "jit" explicitly (beats debugger downgrade)
    bool aot_explicit = false;  // config set "aot"/"mode" explicitly
    // Unset = ART default threshold. 0 = compile at first use (explicit opt-in).
    std::optional<std::uint16_t> jit_threshold;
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
