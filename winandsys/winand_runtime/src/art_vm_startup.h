#pragma once

#include <filesystem>
#include <string>

namespace winand::runtime {

std::wstring StartJavaVm(const std::filesystem::path& system, void* entry,
                         void* register_framework, bool& vm_created);

} // namespace winand::runtime
