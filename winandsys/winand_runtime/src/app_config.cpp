#include "app_config.h"

#include <stdexcept>
#include <string>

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

} // namespace winand::runtime
