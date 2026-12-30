#pragma once

#include <windows.h>

#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace winand::runtime {

inline std::wstring ReadVersionString(const std::filesystem::path& executable, const wchar_t* name) {
    DWORD ignored = 0;
    const DWORD size = ::GetFileVersionInfoSizeW(executable.c_str(), &ignored);
    if (!size) return {};
    if (size > 1024 * 1024)
        throw std::runtime_error("WinAnd executable version metadata exceeds 1 MiB");
    std::vector<char> bytes(size);
    if (!::GetFileVersionInfoW(executable.c_str(), 0, size, bytes.data()))
        throw std::runtime_error("Cannot read WinAnd executable version metadata");
    std::wstring query = L"\\StringFileInfo\\040904B0\\";
    query += name;
    wchar_t* value = nullptr;
    UINT length = 0;
    if (!::VerQueryValueW(bytes.data(), query.c_str(), reinterpret_cast<void**>(&value), &length) ||
        !value || !length)
        return {};
    return std::wstring(value);
}

} // namespace winand::runtime
