#pragma once

#include <windows.h>
#include "value.h"
#include <filesystem>
#include <map>

namespace winand::devtools {

class ProcessInspector {
public:
    explicit ProcessInspector(DWORD pid);
    ~ProcessInspector();
    ProcessInspector(const ProcessInspector&) = delete;
    ProcessInspector& operator=(const ProcessInspector&) = delete;
    DWORD Pid() const noexcept { return pid_; }
    Value::Object Metrics() const;
    Value::Array Windows() const;
    Value::Array Modules() const;
    Value::Array SampleInstructionPointers(size_t& cursor) const;
    Value::Object Vfs() const;
    Value::Object VfsDirectory(const std::wstring& guest, size_t offset = 0, size_t count = 100) const;
    Value::Object Application() const;
    bool Running() const noexcept;
private:
    DWORD pid_;
    HANDLE process_ = nullptr;
};
Value::Object InspectPackage(const std::filesystem::path& path);

} // namespace winand::devtools
