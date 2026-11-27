#pragma once

#include "encoding.h"
#include "value.h"

#include <cstdint>
#include <filesystem>

namespace winand {

class JsonDeserializer {
public:
    static Value Deserialize(std::wstring_view text);
    static Value Load(const std::filesystem::path& path);
};

class JsoncDeserializer {
public:
    static Value Deserialize(std::wstring_view text);
    static Value Load(const std::filesystem::path& path);
};

class JsonSerializer {
public:
    // 0 is compact, 1 to 254 are spaces per level, and 255 is one tab per level.
    static std::wstring Serialize(const Value& value, std::uint8_t indent = 2);
    static bool Save(const std::filesystem::path& path, const Value& value,
                     Encoding encoding = Encoding::Utf8, std::uint8_t indent = 2);
};

} // namespace winand
