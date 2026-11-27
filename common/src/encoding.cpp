#include "encoding.h"

#include <Windows.h>

#include <cstdint>
#include <limits>
#include <stdexcept>

namespace winand {
namespace {

std::string_view bom(Encoding encoding) {
    switch (encoding) {
    case Encoding::Utf8: return "\xEF\xBB\xBF";
    case Encoding::Utf16LE: return "\xFF\xFE";
    case Encoding::Utf16BE: return "\xFE\xFF";
    case Encoding::Utf32LE: return {"\xFF\xFE\0\0", 4};
    case Encoding::Utf32BE: return {"\0\0\xFE\xFF", 4};
    case Encoding::Ansi: return {};
    }
    throw std::invalid_argument("Unknown text encoding");
}

int windows_length(size_t size) {
    if (size > static_cast<size_t>((std::numeric_limits<int>::max)()))
        throw std::length_error("Text is too large");
    return static_cast<int>(size);
}

bool is_high_surrogate(std::uint32_t value) {
    return value >= 0xd800 && value <= 0xdbff;
}

bool is_low_surrogate(std::uint32_t value) {
    return value >= 0xdc00 && value <= 0xdfff;
}

std::uint32_t read_scalar(std::wstring_view text, size_t& index) {
    const auto first = static_cast<std::uint32_t>(text[index++]);
    if (is_high_surrogate(first)) {
        if (index == text.size() || !is_low_surrogate(text[index]))
            throw std::runtime_error("Invalid UTF-16 surrogate pair");
        return 0x10000 + ((first - 0xd800) << 10) + (text[index++] - 0xdc00);
    }
    if (is_low_surrogate(first))
        throw std::runtime_error("Unexpected UTF-16 low surrogate");
    return first;
}

void append_scalar(std::wstring& text, std::uint32_t scalar) {
    if (scalar > 0x10ffff || is_high_surrogate(scalar) || is_low_surrogate(scalar))
        throw std::runtime_error("Invalid UTF-32 code point");
    if (scalar <= 0xffff) {
        text.push_back(static_cast<wchar_t>(scalar));
    } else {
        scalar -= 0x10000;
        text.push_back(static_cast<wchar_t>(0xd800 + (scalar >> 10)));
        text.push_back(static_cast<wchar_t>(0xdc00 + (scalar & 0x3ff)));
    }
}

bool is_utf16(Encoding encoding) {
    return encoding == Encoding::Utf16LE || encoding == Encoding::Utf16BE;
}

bool is_little_endian(Encoding encoding) {
    return encoding == Encoding::Utf16LE || encoding == Encoding::Utf32LE;
}

std::wstring decode_unicode(std::string_view bytes, Encoding encoding) {
    const bool utf16 = is_utf16(encoding);
    const size_t width = utf16 ? 2 : 4;
    if (bytes.size() % width != 0)
        throw std::runtime_error("Incomplete Unicode code unit");

    std::wstring text;
    text.reserve(bytes.size() / width);
    for (size_t offset = 0; offset < bytes.size(); offset += width) {
        std::uint32_t unit = 0;
        for (size_t byte = 0; byte < width; ++byte) {
            const auto index = is_little_endian(encoding) ? width - 1 - byte : byte;
            unit = (unit << 8) | static_cast<unsigned char>(bytes[offset + index]);
        }
        if (utf16)
            text.push_back(static_cast<wchar_t>(unit));
        else
            append_scalar(text, unit);
    }
    if (utf16) {
        for (size_t index = 0; index < text.size();)
            read_scalar(text, index);
    }
    return text;
}

void append_unit(std::string& bytes, std::uint32_t unit, size_t width, bool little_endian) {
    for (size_t byte = 0; byte < width; ++byte) {
        const auto shift = 8 * (little_endian ? byte : width - 1 - byte);
        bytes.push_back(static_cast<char>((unit >> shift) & 0xff));
    }
}

std::wstring decode_multibyte(std::string_view bytes, UINT code_page) {
    if (bytes.empty()) return {};
    const int size = windows_length(bytes.size());
    const int count = MultiByteToWideChar(code_page, MB_ERR_INVALID_CHARS, bytes.data(), size, nullptr, 0);
    if (!count)
        throw std::runtime_error("Failed to decode text");
    std::wstring text(count, L'\0');
    if (!MultiByteToWideChar(code_page, MB_ERR_INVALID_CHARS, bytes.data(), size, text.data(), count))
        throw std::runtime_error("Failed to decode text");
    return text;
}

void append_multibyte(std::string& bytes, std::wstring_view text, UINT code_page) {
    if (text.empty()) return;
    const int size = windows_length(text.size());
    BOOL used_default = FALSE;
    auto* substituted = code_page == CP_UTF8 ? nullptr : &used_default;
    const DWORD flags = code_page == CP_UTF8 ? WC_ERR_INVALID_CHARS : WC_NO_BEST_FIT_CHARS;
    const int count = WideCharToMultiByte(code_page, flags, text.data(), size, nullptr, 0, nullptr, substituted);
    if (!count || used_default)
        throw std::runtime_error("Text cannot be represented in the requested encoding");
    const auto offset = bytes.size();
    bytes.resize(offset + count);
    if (!WideCharToMultiByte(code_page, flags, text.data(), size, bytes.data() + offset, count,
                             nullptr, substituted) || used_default)
        throw std::runtime_error("Failed to encode text");
}

} // namespace

Encoding detect_encoding(std::string_view input) {
    // UTF-32 LE starts with the UTF-16 LE BOM.
    for (const auto encoding : {Encoding::Utf32LE, Encoding::Utf32BE, Encoding::Utf8,
                                Encoding::Utf16LE, Encoding::Utf16BE}) {
        if (input.starts_with(bom(encoding)))
            return encoding;
    }
    if (input.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            input.data(), windows_length(input.size()), nullptr, 0))
        return Encoding::Utf8;
    return Encoding::Ansi;
}

std::wstring decode_text(std::string_view input) {
    return decode_text(input, detect_encoding(input));
}

std::wstring decode_text(std::string_view input, Encoding encoding) {
    const auto marker = bom(encoding);
    if (input.starts_with(marker))
        input.remove_prefix(marker.size());
    if (encoding == Encoding::Utf8 || encoding == Encoding::Ansi)
        return decode_multibyte(input, encoding == Encoding::Utf8 ? CP_UTF8 : GetACP());
    return decode_unicode(input, encoding);
}

std::string encode_text(std::wstring_view input, Encoding encoding, bool include_bom) {
    const auto marker = bom(encoding);
    std::string bytes(include_bom ? marker : std::string_view{});
    if (encoding == Encoding::Utf8 || encoding == Encoding::Ansi) {
        append_multibyte(bytes, input, encoding == Encoding::Utf8 ? CP_UTF8 : GetACP());
    } else {
        const bool utf16 = is_utf16(encoding);
        const bool little_endian = is_little_endian(encoding);
        for (size_t index = 0; index < input.size();) {
            const auto start = index;
            const auto scalar = read_scalar(input, index);
            if (utf16) {
                for (size_t unit = start; unit < index; ++unit)
                    append_unit(bytes, input[unit], 2, little_endian);
            } else {
                append_unit(bytes, scalar, 4, little_endian);
            }
        }
    }
    return bytes;
}

std::wstring utf16(std::string_view input) {
    return decode_multibyte(input, CP_UTF8);
}

} // namespace winand
