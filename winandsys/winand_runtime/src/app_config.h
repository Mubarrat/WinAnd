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
    // AOT on by default (verified app OAT, generated in the background
    // after the first frame on a cache miss). JIT is OFF by default:
    // repeated live launches show an intermittent startup deadlock
    // (~15% of launches, window never appears) that occurs only with
    // the JIT thread pool present -- interpreted and AOT-only modes
    // never reproduced it across dozens of launches. Captured stalls
    // show SuspendAll/barrier waits with threads blocked in monitor
    // and class-linker lock acquisition during startup class loading.
    // Explicit "jit": true re-enables it. Under a debugger any JIT is
    // downgraded unless explicitly configured (see art_bridge).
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
