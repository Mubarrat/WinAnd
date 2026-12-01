#pragma once

#include "value.h"
#include <filesystem>
#include <string_view>
#include <optional>
#include <cstdint>

namespace winand::devtools {
class LiveCapture;
std::wstring FormatConsoleOutput(std::string_view output);
class DiagnosticSession {
public:
    void Start(uint32_t pid);
    Value::Object Read(const LiveCapture& live, size_t offset);
    Value::Object Export(const LiveCapture& live, const std::filesystem::path& path);
private:
    Value::Object Summary(const LiveCapture& live) const;
    void Ingest(std::string_view output);
    std::wstring id_;
    Value::Array events_;
    std::optional<size_t> first_failure_;
    size_t launch_ = 0;
    size_t position_ = 0;
};
} // namespace winand::devtools
