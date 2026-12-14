#include "app_config.h"

#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <cmath>

namespace winand::runtime {

AppGraphicsMode GraphicsModeFromAppConfig(const winand::Value& config) {
    const auto* graphics = config.lookup({L"graphics"});
    if (!graphics) return AppGraphicsMode::gpu;
    if (!std::holds_alternative<winand::Value::Object>(graphics->data))
        throw std::runtime_error("App config 'graphics' value must be an object");

    const auto* renderer_value = graphics->lookup({L"renderer"});
    if (!renderer_value) return AppGraphicsMode::gpu;
    const auto* renderer = std::get_if<std::wstring>(&renderer_value->data);
    if (!renderer)
        throw std::runtime_error("App config 'graphics.renderer' must be 'gpu' or 'software'");
    if (*renderer == L"gpu") return AppGraphicsMode::gpu;
    if (*renderer == L"software") return AppGraphicsMode::software;
    throw std::runtime_error("App config 'graphics.renderer' must be 'gpu' or 'software'");
}

namespace {

const winand::Value* OptimizationConfig(const winand::Value& config) {
    const auto* runtime = config.lookup({L"runtime"});
    if (!runtime) return nullptr;
    if (!std::holds_alternative<winand::Value::Object>(runtime->data))
        throw std::runtime_error("App config 'runtime' value must be an object");
    const auto* optimization = runtime->lookup({L"optimization"});
    if (optimization && !std::holds_alternative<winand::Value::Object>(optimization->data))
        throw std::runtime_error("App config 'runtime.optimization' value must be an object");
    return optimization;
}

const winand::Value* LoadingConfig(const winand::Value& config) {
    const auto* runtime = config.lookup({L"runtime"});
    if (!runtime) return nullptr;
    if (!std::holds_alternative<winand::Value::Object>(runtime->data))
        throw std::runtime_error("App config 'runtime' value must be an object");
    const auto* loading = runtime->lookup({L"loading"});
    if (loading && !std::holds_alternative<winand::Value::Object>(loading->data))
        throw std::runtime_error("App config 'runtime.loading' value must be an object");
    return loading;
}

} // namespace

AppOptimizationMode OptimizationModeFromAppConfig(const winand::Value& config) {
    const auto* optimization = OptimizationConfig(config);
    if (!optimization) return AppOptimizationMode::aot;
    const auto* mode_value = optimization->lookup({L"mode"});
    if (!mode_value) return AppOptimizationMode::aot;
    const auto* mode = std::get_if<std::wstring>(&mode_value->data);
    if (!mode)
        throw std::runtime_error(
            "App config 'runtime.optimization.mode' must be 'interpreted' or 'aot'");
    if (*mode == L"interpreted") return AppOptimizationMode::interpreted;
    if (*mode == L"aot") return AppOptimizationMode::aot;
    throw std::runtime_error(
        "App config 'runtime.optimization.mode' must be 'interpreted' or 'aot'");
}

AppOptimization OptimizationFromAppConfig(const winand::Value& config) {
    AppOptimization result;
    switch (OptimizationModeFromAppConfig(config)) {
        // Explicit interpreted mode keeps its legacy meaning (no compiled
        // execution at all) unless jit/aot are set explicitly below. AOT
        // mode enables the verified app OAT path; JIT stays opt-in (see
        // AppOptimization: JIT-on startup intermittently deadlocks).
        case AppOptimizationMode::interpreted: result.aot = false; result.jit = false; break;
        case AppOptimizationMode::aot: result.aot = true; result.jit = false; break;
    }
    const auto* optimization = OptimizationConfig(config);
    if (!optimization) return result;
    result.aot_explicit = optimization->lookup({L"aot"}) != nullptr ||
        optimization->lookup({L"mode"}) != nullptr;
    for (const auto& [key, destination] : {
             std::pair{std::wstring_view(L"aot"), &result.aot},
             std::pair{std::wstring_view(L"jit"), &result.jit}}) {
        const auto* value = optimization->lookup({key});
        if (!value) continue;
        if (key == L"jit") result.jit_explicit = true;
        const auto* enabled = std::get_if<bool>(&value->data);
        if (!enabled)
            throw std::runtime_error(
                "App config 'runtime.optimization.aot' and 'jit' values must be booleans");
        *destination = *enabled;
    }
    if (const auto* threshold_value = optimization->lookup({L"jit_threshold"})) {
        const auto* threshold = std::get_if<double>(&threshold_value->data);
        if (!threshold || !std::isfinite(*threshold) || std::floor(*threshold) != *threshold ||
            *threshold < 0 || *threshold > 65535) {
            throw std::runtime_error(
                "App config 'runtime.optimization.jit_threshold' must be an integer from 0 to 65535");
        }
        if (!result.jit) {
            throw std::runtime_error(
                "App config 'runtime.optimization.jit_threshold' requires jit=true");
        }
        result.jit_threshold = static_cast<std::uint16_t>(*threshold);
    }
    return result;
}

std::optional<std::filesystem::path> AppOatCacheDirectoryFromAppConfig(
    const winand::Value& config) {
    const auto* optimization = OptimizationConfig(config);
    if (!optimization) return std::nullopt;
    const auto* directory_value = optimization->lookup({L"cache_directory"});
    if (!directory_value) return std::nullopt;
    const auto* directory = std::get_if<std::wstring>(&directory_value->data);
    if (!directory || directory->empty())
        throw std::runtime_error(
            "App config 'runtime.optimization.cache_directory' must be a nonempty absolute path");
    const std::filesystem::path path(*directory);
    if (!path.is_absolute())
        throw std::runtime_error(
            "App config 'runtime.optimization.cache_directory' must be absolute");
    return path.lexically_normal();
}

std::filesystem::path ResolveAppOatCacheDirectory(
    const winand::Value& config, const std::filesystem::path& data_root) {
    if (const auto configured = AppOatCacheDirectoryFromAppConfig(config))
        return *configured;
    if (data_root.empty() || !data_root.is_absolute())
        throw std::runtime_error("WinAnd data root for the OAT cache must be absolute");
    return (data_root / L"dalvik-cache").lexically_normal();
}

std::optional<std::size_t> ElfWorkerLimitFromAppConfig(const winand::Value& config) {
    const auto* loading = LoadingConfig(config);
    if (!loading) return std::nullopt;
    const auto* workers_value = loading->lookup({L"elf_workers"});
    if (!workers_value) return std::nullopt;
    const auto* workers = std::get_if<double>(&workers_value->data);
    if (!workers || !std::isfinite(*workers) || std::floor(*workers) != *workers ||
        *workers < 1 || *workers > 32)
        throw std::runtime_error(
            "App config 'runtime.loading.elf_workers' must be an integer from 1 to 32");
    return static_cast<std::size_t>(*workers);
}

std::optional<std::size_t> ParallelGcThreadCountFromAppConfig(const winand::Value& config) {
    const auto* loading = LoadingConfig(config);
    if (!loading) return std::nullopt;
    const auto* threads_value = loading->lookup({L"gc_threads"});
    if (!threads_value) return std::nullopt;
    const auto* threads = std::get_if<double>(&threads_value->data);
    if (!threads || !std::isfinite(*threads) || std::floor(*threads) != *threads ||
        *threads < 1 || *threads > 32)
        throw std::runtime_error(
            "App config 'runtime.loading.gc_threads' must be an integer from 1 to 32");
    return static_cast<std::size_t>(*threads);
}

std::optional<AppGcCollector> GcCollectorFromAppConfig(const winand::Value& config) {
    const auto* loading = LoadingConfig(config);
    if (!loading) return std::nullopt;
    const auto* collector_value = loading->lookup({L"gc_collector"});
    if (!collector_value) return std::nullopt;
    const auto* collector = std::get_if<std::wstring>(&collector_value->data);
    if (!collector)
        throw std::runtime_error(
            "App config 'runtime.loading.gc_collector' must be 'cc' or 'cmc'");
    if (*collector == L"cc") return AppGcCollector::cc;
    if (*collector == L"cmc") return AppGcCollector::cmc;
    throw std::runtime_error(
        "App config 'runtime.loading.gc_collector' must be 'cc' or 'cmc'");
}

} // namespace winand::runtime
