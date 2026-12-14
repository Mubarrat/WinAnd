#include "app_config.h"

#include <iostream>
#include <stdexcept>

namespace {

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void RendererModeUsesPerAppConfigAndDefaultsToGpu() {
    const auto empty = winand::Value{winand::Value::Object{}};
    Require(winand::runtime::GraphicsModeFromAppConfig(empty) ==
            winand::runtime::AppGraphicsMode::gpu,
        "Missing graphics.renderer did not default to GPU");

    const auto software = winand::Value::deserializeJsonc(
        LR"({"runtime":{"winandsys":"../runtime"},"graphics":{"renderer":"software"}})");
    Require(winand::runtime::GraphicsModeFromAppConfig(software) ==
            winand::runtime::AppGraphicsMode::software,
        "Per-app software renderer selection was ignored");

    const auto gpu = winand::Value::deserializeJsonc(
        LR"({"graphics":{"renderer":"gpu"}})");
    Require(winand::runtime::GraphicsModeFromAppConfig(gpu) ==
            winand::runtime::AppGraphicsMode::gpu,
        "Per-app GPU renderer selection was ignored");

    bool invalid_rejected = false;
    try {
        (void)winand::runtime::GraphicsModeFromAppConfig(
            winand::Value::deserializeJsonc(LR"({"graphics":{"renderer":"other"}})"));
    } catch (const std::runtime_error&) {
        invalid_rejected = true;
    }
    Require(invalid_rejected, "Unsupported graphics.renderer value was accepted");
}

void AppOptimizationDefaultsToAotWithJitOptIn() {
    const auto empty = winand::Value{winand::Value::Object{}};
    Require(winand::runtime::OptimizationModeFromAppConfig(empty) ==
            winand::runtime::AppOptimizationMode::aot,
        "Missing runtime.optimization.mode did not default to AOT");
    const auto defaults = winand::runtime::OptimizationFromAppConfig(empty);
    Require(defaults.aot && !defaults.jit && !defaults.jit_threshold &&
            !defaults.aot_explicit && !defaults.jit_explicit,
        "Missing runtime.optimization did not default to full JIT+AOT with ART threshold");

    const auto explicit_flags = winand::runtime::OptimizationFromAppConfig(
        winand::Value::deserializeJsonc(
            LR"({"runtime":{"optimization":{"mode":"interpreted","jit":true}}})"));
    Require(explicit_flags.jit_explicit && explicit_flags.aot_explicit,
        "Explicit mode/jit keys were not recorded for debugger downgrade checks");

    const auto aot = winand::Value::deserializeJsonc(
        LR"({"runtime":{"optimization":{"mode":"aot"}}})");
    Require(winand::runtime::OptimizationModeFromAppConfig(aot) ==
            winand::runtime::AppOptimizationMode::aot,
        "Explicit AOT mode was ignored");

    const auto interpreted = winand::Value::deserializeJsonc(
        LR"({"runtime":{"optimization":{"mode":"interpreted"}}})");
    Require(winand::runtime::OptimizationModeFromAppConfig(interpreted) ==
            winand::runtime::AppOptimizationMode::interpreted,
        "Explicit interpreter mode was ignored");

    const auto combined = winand::Value::deserializeJsonc(
        LR"({"runtime":{"optimization":{"aot":true,"jit":true,"jit_threshold":1}}})");
    const auto selected = winand::runtime::OptimizationFromAppConfig(combined);
    Require(selected.aot && selected.jit && selected.jit_threshold == 1,
        "Independently enabled AOT and JIT were not both selected");

    const auto jit_only = winand::Value::deserializeJsonc(
        LR"({"runtime":{"optimization":{"mode":"interpreted","jit":true}}})");
    const auto jit = winand::runtime::OptimizationFromAppConfig(jit_only);
    Require(!jit.aot && jit.jit, "JIT-only configuration unexpectedly enabled AOT");

    const auto interpreted_defaults = winand::runtime::OptimizationFromAppConfig(interpreted);
    Require(!interpreted_defaults.aot && !interpreted_defaults.jit,
        "Explicit interpreted mode did not disable compiled execution by default");

    const auto tuned_jit = winand::Value::deserializeJsonc(
        LR"({"runtime":{"optimization":{"jit":true,"jit_threshold":32768}}})");
    Require(winand::runtime::OptimizationFromAppConfig(tuned_jit).jit_threshold == 32768,
        "Configured ART JIT threshold was not retained");

    const auto jit_at_first_use = winand::Value::deserializeJsonc(
        LR"({"runtime":{"optimization":{"jit":true,"jit_threshold":0}}})");
    Require(winand::runtime::OptimizationFromAppConfig(jit_at_first_use).jit_threshold == 0,
        "Zero JIT threshold was not retained for first-use compilation");

    const auto legacy_aot = winand::runtime::OptimizationFromAppConfig(aot);
    Require(legacy_aot.aot && !legacy_aot.jit && !legacy_aot.jit_threshold,
        "Legacy mode=aot must default to AOT-only (JIT-on intermittently deadlocks at startup)");
}

void AppOatCacheDirectoryIsOptionalAndMustBeAbsolute() {
    const auto empty = winand::Value{winand::Value::Object{}};
    Require(!winand::runtime::AppOatCacheDirectoryFromAppConfig(empty),
        "Missing OAT cache directory should use the runtime default");

    const auto configured = winand::Value::deserializeJsonc(
        LR"({"runtime":{"optimization":{"cache_directory":"C:/WinAnd/oat-cache"}}})");
    const auto path = winand::runtime::AppOatCacheDirectoryFromAppConfig(configured);
    Require(path && path->is_absolute() &&
            *path == std::filesystem::path(L"C:/WinAnd/oat-cache"),
        "Configured absolute OAT cache directory was not retained");

    bool relative_rejected = false;
    try {
        (void)winand::runtime::AppOatCacheDirectoryFromAppConfig(
            winand::Value::deserializeJsonc(
                LR"({"runtime":{"optimization":{"cache_directory":"cache/oat"}}})"));
    } catch (const std::runtime_error&) {
        relative_rejected = true;
    }
    Require(relative_rejected, "Relative OAT cache directory was accepted");

    const auto data_root = std::filesystem::path(L"C:/Users/test/AppData/Local/WinAnd/data");
    Require(winand::runtime::ResolveAppOatCacheDirectory(empty, data_root) ==
            data_root / L"dalvik-cache",
        "Default OAT cache directory was not placed under the WinAnd data root");
    Require(winand::runtime::ResolveAppOatCacheDirectory(configured, data_root) == *path,
        "Configured OAT cache directory did not override the default");

    bool invalid_root_rejected = false;
    try {
        (void)winand::runtime::ResolveAppOatCacheDirectory(empty, L"relative-data");
    } catch (const std::runtime_error&) {
        invalid_root_rejected = true;
    }
    Require(invalid_root_rejected, "Relative WinAnd data root was accepted");
}

void AppOptimizationConfigRejectsMalformedValues() {
    for (const auto* json : {
             LR"({"runtime":{"optimization":true}})",
             LR"({"runtime":{"optimization":{"mode":"jit"}}})",
             LR"({"runtime":{"optimization":{"jit":"yes"}}})",
             LR"({"runtime":{"optimization":{"jit":false,"jit_threshold":1}}})",
             LR"({"runtime":{"optimization":{"jit":true,"jit_threshold":65536}}})",
             LR"({"runtime":{"optimization":{"jit":true,"jit_threshold":1.5}}})",
             LR"({"runtime":{"optimization":{"cache_directory":3}}})"}) {
        bool rejected = false;
        try {
            const auto value = winand::Value::deserializeJsonc(json);
            (void)winand::runtime::OptimizationModeFromAppConfig(value);
            (void)winand::runtime::OptimizationFromAppConfig(value);
            (void)winand::runtime::AppOatCacheDirectoryFromAppConfig(value);
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        Require(rejected, "Malformed runtime.optimization config was accepted");
    }
}

void ElfWorkerLimitIsIndependentAndBounded() {
    const auto empty = winand::Value{winand::Value::Object{}};
    Require(!winand::runtime::ElfWorkerLimitFromAppConfig(empty),
        "Missing ELF worker setting should use the runtime default");
    for (const auto workers : {1, 8, 16, 32}) {
        const auto config = winand::Value::deserializeJsonc(
            L"{\"runtime\":{\"loading\":{\"elf_workers\":" +
            std::to_wstring(workers) + L"}}}");
        const auto selected = winand::runtime::ElfWorkerLimitFromAppConfig(config);
        Require(selected && *selected == static_cast<std::size_t>(workers),
            "Configured ELF worker count was not applied");
    }
    for (const auto* json : {
             LR"({"runtime":{"loading":true}})",
             LR"({"runtime":{"loading":{"elf_workers":0}}})",
             LR"({"runtime":{"loading":{"elf_workers":33}}})",
             LR"({"runtime":{"loading":{"elf_workers":2.5}}})",
             LR"({"runtime":{"loading":{"elf_workers":"8"}}})"}) {
        bool rejected = false;
        try {
            (void)winand::runtime::ElfWorkerLimitFromAppConfig(
                winand::Value::deserializeJsonc(json));
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        Require(rejected, "Malformed or out-of-range ELF worker setting was accepted");
    }
}

void ParallelGcThreadCountIsIndependentAndBounded() {
    const auto empty = winand::Value{winand::Value::Object{}};
    Require(!winand::runtime::ParallelGcThreadCountFromAppConfig(empty),
        "Missing GC thread setting should use the ART default");
    for (const auto threads : {1, 4, 16, 32}) {
        const auto config = winand::Value::deserializeJsonc(
            L"{\"runtime\":{\"loading\":{\"gc_threads\":" +
            std::to_wstring(threads) + L"}}}");
        const auto selected = winand::runtime::ParallelGcThreadCountFromAppConfig(config);
        Require(selected && *selected == static_cast<std::size_t>(threads),
            "Configured GC thread count was not applied");
    }
    for (const auto* json : {
             LR"({"runtime":{"loading":true}})",
             LR"({"runtime":{"loading":{"gc_threads":0}}})",
             LR"({"runtime":{"loading":{"gc_threads":33}}})",
             LR"({"runtime":{"loading":{"gc_threads":2.5}}})",
             LR"({"runtime":{"loading":{"gc_threads":"4"}}})"}) {
        bool rejected = false;
        try {
            (void)winand::runtime::ParallelGcThreadCountFromAppConfig(
                winand::Value::deserializeJsonc(json));
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        Require(rejected, "Malformed or out-of-range GC thread setting was accepted");
    }
}

void GcCollectorCanBeSelectedIndependently() {
    const auto empty = winand::Value{winand::Value::Object{}};
    Require(!winand::runtime::GcCollectorFromAppConfig(empty),
        "Missing GC collector setting should preserve the ART default");

    const auto cc = winand::Value::deserializeJsonc(
        LR"({"runtime":{"loading":{"gc_collector":"cc"}}})");
    Require(winand::runtime::GcCollectorFromAppConfig(cc) ==
            winand::runtime::AppGcCollector::cc,
        "Configured CC collector was not applied");

    const auto cmc = winand::Value::deserializeJsonc(
        LR"({"runtime":{"loading":{"gc_collector":"cmc"}}})");
    Require(winand::runtime::GcCollectorFromAppConfig(cmc) ==
            winand::runtime::AppGcCollector::cmc,
        "Configured CMC collector was not applied");

    for (const auto* json : {
             LR"({"runtime":{"loading":true}})",
             LR"({"runtime":{"loading":{"gc_collector":"other"}}})",
             LR"({"runtime":{"loading":{"gc_collector":4}}})"}) {
        bool rejected = false;
        try {
            (void)winand::runtime::GcCollectorFromAppConfig(
                winand::Value::deserializeJsonc(json));
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        Require(rejected, "Malformed runtime.loading.gc_collector was accepted");
    }
}

} // namespace

int main() {
    try {
        RendererModeUsesPerAppConfigAndDefaultsToGpu();
        AppOptimizationDefaultsToAotWithJitOptIn();
        AppOatCacheDirectoryIsOptionalAndMustBeAbsolute();
        AppOptimizationConfigRejectsMalformedValues();
        ElfWorkerLimitIsIndependentAndBounded();
        ParallelGcThreadCountIsIndependentAndBounded();
        GcCollectorCanBeSelectedIndependently();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
