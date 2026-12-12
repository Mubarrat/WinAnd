#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace winand::runtime {

// Reads only the ZIP end record and central directory. APK dex files are
// stored at the archive root as classes*.dex.
bool ApkContainsDex(std::span<const char> archive);
bool ApkFileContainsDex(const std::filesystem::path& path);

struct AppOatDexInput {
    std::wstring guest_path;
    bool contains_dex = false;
};

struct AppOatCompilerInputs {
    std::vector<std::wstring> arguments;
    std::wstring class_loader_context;
};

// Build ordered dex2oat input pairs and the ART PCL context for the first
// DexClassLoader element. The first APK is the base package and must contain
// dex code.
AppOatCompilerInputs BuildAppOatCompilerInputs(
    std::span<const AppOatDexInput> apk_inputs);

} // namespace winand::runtime
