#include "app_dex_file.h"

#include <Windows.h>

#include <system_error>

namespace winand::runtime {

void MarkDexSourceReadOnly(const std::filesystem::path& path) {
    const DWORD attributes = ::GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        !::SetFileAttributesW(path.c_str(), attributes | FILE_ATTRIBUTE_READONLY)) {
        throw std::system_error(static_cast<int>(::GetLastError()), std::system_category(),
                                "Cannot mark staged APK read-only for ART DEX loading");
    }
}

void ClearDexSourceReadOnly(const std::filesystem::path& path) noexcept {
    DWORD attributes = ::GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_READONLY)) return;
    attributes &= ~FILE_ATTRIBUTE_READONLY;
    if (!attributes) attributes = FILE_ATTRIBUTE_NORMAL;
    ::SetFileAttributesW(path.c_str(), attributes);
}

} // namespace winand::runtime
