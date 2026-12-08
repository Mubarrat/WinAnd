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

} // namespace

int main() {
    try {
        RendererModeUsesPerAppConfigAndDefaultsToGpu();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
