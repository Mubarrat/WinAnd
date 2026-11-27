#pragma once

#include <string>
#include <string_view>

namespace winand {

enum class Encoding {
    Utf8,
    Utf16LE,
    Utf16BE,
    Utf32LE,
    Utf32BE,
    Ansi
};

// Detects a Unicode BOM, then checks for UTF-8, then falls back to the Windows ANSI code page.
Encoding detect_encoding(std::string_view input);

std::wstring decode_text(std::string_view input);
// Removes a BOM matching the specified encoding, if present.
std::wstring decode_text(std::string_view input, Encoding encoding);
std::string encode_text(std::wstring_view input, Encoding encoding, bool include_bom = false);

// Converts UTF-8 to UTF-16 while preserving a leading U+FEFF.
std::wstring utf16(std::string_view input);

} // namespace winand
