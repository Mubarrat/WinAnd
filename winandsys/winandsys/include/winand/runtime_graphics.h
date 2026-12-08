#pragma once

#include <cstdint>
#include <filesystem>

namespace winand::ipc {

enum class RuntimeGraphicsMode : std::uint32_t {
    automatic = 0,
    gpu = 1,
    software = 2,
};

struct RuntimeGraphicsConfig {
    RuntimeGraphicsMode mode = RuntimeGraphicsMode::automatic;
};

RuntimeGraphicsConfig ReadRuntimeGraphicsConfig(const std::filesystem::path& root);
void WriteRuntimeGraphicsConfig(const std::filesystem::path& root,
                                RuntimeGraphicsMode mode);

} // namespace winand::ipc
