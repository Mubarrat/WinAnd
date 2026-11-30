#pragma once

#include "android_engine.h"

#include <filesystem>
#include <string>

namespace winand::runtime {

std::wstring ProbeJavaVm(const std::filesystem::path& system, void* entry,
                         const WinAndGuestV1& guest, void* register_framework, bool* vm_created = nullptr);

} // namespace winand::runtime
