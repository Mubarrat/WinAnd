#include "winand/runtime_graphics.h"

#include <windows.h>

#include <fstream>
#include <stdexcept>
#include <string>

namespace winand::ipc {
namespace {

constexpr std::uint32_t graphics_magic = 0x31524757; // WGR1
constexpr std::uint32_t graphics_version = 1;

struct RuntimeGraphicsRecord {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint32_t mode;
    std::uint32_t reserved;
};

static_assert(sizeof(RuntimeGraphicsRecord) == 16);

std::filesystem::path ConfigPath(const std::filesystem::path& root) {
    return root / L"config" / L"graphics.bin";
}

bool ValidMode(std::uint32_t mode) {
    return mode <= static_cast<std::uint32_t>(RuntimeGraphicsMode::software);
}

} // namespace

RuntimeGraphicsConfig ReadRuntimeGraphicsConfig(const std::filesystem::path& root) {
    const auto path = ConfigPath(root);
    if (!std::filesystem::exists(path)) return {};

    if (std::filesystem::file_size(path) != sizeof(RuntimeGraphicsRecord))
        throw std::runtime_error("Invalid WinAnd graphics configuration size");

    RuntimeGraphicsRecord record{};
    std::ifstream stream(path, std::ios::binary);
    if (!stream.read(reinterpret_cast<char*>(&record), sizeof(record)) ||
        record.magic != graphics_magic || record.version != graphics_version ||
        record.reserved != 0 || !ValidMode(record.mode))
        throw std::runtime_error("Invalid WinAnd graphics configuration record");

    return {static_cast<RuntimeGraphicsMode>(record.mode)};
}

void WriteRuntimeGraphicsConfig(const std::filesystem::path& root,
                                RuntimeGraphicsMode mode) {
    const auto mode_value = static_cast<std::uint32_t>(mode);
    if (!ValidMode(mode_value))
        throw std::runtime_error("Invalid WinAnd graphics mode");

    const auto path = ConfigPath(root);
    std::filesystem::create_directories(path.parent_path());
    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(GetCurrentThreadId()) + L".tmp";

    const RuntimeGraphicsRecord record{graphics_magic, graphics_version, mode_value, 0};
    try {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        stream.write(reinterpret_cast<const char*>(&record), sizeof(record));
        stream.close();
        if (!stream || !MoveFileExW(temporary.c_str(), path.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("Cannot publish WinAnd graphics configuration");
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}

} // namespace winand::ipc
