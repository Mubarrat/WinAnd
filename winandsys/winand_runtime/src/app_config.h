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
    // AOT on by default (verified app OAT, generated in
    // the background after the first frame on a cache miss). JIT is
    // opt-in: with FS-TLS emission, JIT-compiled code corrupts values
    // (object pointers become small integers) during resize storms and
    // crashes the process -- reproduced deterministically, root cause
    // not yet isolated (emission byte-verified correct; corruption
    // follows JIT compilation bursts, interpreter/AOT paths are stable).
    // Set "jit": true explicitly to re-enable for investigation. Under a
    // debugger the JIT is downgraded unless explicitly configured
    // (see art_bridge).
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
