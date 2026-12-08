#pragma once

#include "value.h"

namespace winand::runtime {

enum class AppGraphicsMode {
    gpu,
    software,
};

AppGraphicsMode GraphicsModeFromAppConfig(const winand::Value& config);

} // namespace winand::runtime
