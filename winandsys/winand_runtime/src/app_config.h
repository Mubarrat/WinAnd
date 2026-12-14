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
    // Full compilation by default: AOT (verified app OAT, generated in
    // the background after the first frame on a cache miss) plus JIT at
    // ART's default threshold. (JIT was temporarily default-off while
    // an intermittent startup stall was investigated; the cause was a
    // lost wakeup in the guest futex core -- MSVC condition-variable
    // notify delivery -- fixed by event-based futex waiters. 50/50
    // JIT-on launches then reached the first frame.) Under a debugger
    // the JIT default is downgraded unless explicitly configured
    // (see art_bridge).
    bool aot = true;
    bool jit = true;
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
