#include "stub/app_info.h"

#include <windows.h>

#include <vector>

namespace winand::stub {

std::wstring QueryAppTitle(const std::filesystem::path& exe_path) {
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(exe_path.c_str(), &handle);
    if (size > 0) {
        std::vector<BYTE> buf(size);
        if (GetFileVersionInfoW(exe_path.c_str(), 0, size, buf.data())) {
            wchar_t* product_name = nullptr;
            UINT len = 0;
            if (VerQueryValueW(buf.data(), L"\\StringFileInfo\\040904B0\\ProductName",
                               reinterpret_cast<void**>(&product_name), &len) &&
                product_name && len > 1) {
                return std::wstring(product_name);
            }
        }
    }
    const auto stem = exe_path.stem().wstring();
    return stem.empty() ? L"WinAnd" : stem;
}

bool AreSameDirectory(const std::filesystem::path& a, const std::filesystem::path& b) {
    std::error_code ec;
    return !a.empty() && !b.empty() && std::filesystem::equivalent(a, b, ec) && !ec;
}

} // namespace winand::stub
