#include "json.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace winand {
namespace {

std::wstring json_text(std::wstring text) {
    bool quoted = false;
    for (size_t i = 0; i < text.size(); ++i) {
        if (quoted && text[i] == L'\\') {
            if (i + 1 < text.size()) ++i;
        } else if (text[i] == L'"') {
            quoted = !quoted;
        } else if (!quoted && text[i] == L'/' && i + 1 < text.size()) {
            if (text[i + 1] == L'/') {
                while (i < text.size() && text[i] != L'\r' && text[i] != L'\n')
                    text[i++] = L' ';
                if (i == text.size()) break;
            } else if (text[i + 1] == L'*') {
                const auto end = text.find(L"*/", i + 2);
                if (end == text.npos)
                    throw std::runtime_error("Unterminated block comment");
                for (; i < end + 2; ++i) {
                    if (text[i] != L'\r' && text[i] != L'\n')
                        text[i] = L' ';
                }
                --i;
            }
        }
    }
    return text;
}

class JsonReader {
public:
    JsonReader(std::wstring_view text, bool allow_trailing_commas)
        : text_(text), allow_trailing_commas_(allow_trailing_commas) {}

    Value read() {
        auto value = parse(0);
        whitespace();
        if (cursor_ != text_.size()) invalid();
        return value;
    }

private:
    [[noreturn]] void invalid() const {
        throw std::runtime_error("Invalid JSON at character " + std::to_string(cursor_ + 1));
    }

    void whitespace() {
        while (cursor_ < text_.size()) {
            const auto ch = text_[cursor_];
            if (ch != L' ' && ch != L'\t' && ch != L'\r' && ch != L'\n') break;
            ++cursor_;
        }
    }

    bool take(wchar_t ch) {
        whitespace();
        if (cursor_ == text_.size() || text_[cursor_] != ch) return false;
        ++cursor_;
        return true;
    }

    wchar_t hex() {
        unsigned result = 0;
        for (int i = 0; i < 4; ++i) {
            if (cursor_ == text_.size()) invalid();
            const wchar_t ch = text_[cursor_++];
            const auto digit = std::wstring_view(L"0123456789abcdefABCDEF").find(ch);
            if (digit == std::wstring_view::npos) invalid();
            result = result * 16 + static_cast<unsigned>(digit >= 16 ? digit - 6 : digit);
        }
        return static_cast<wchar_t>(result);
    }

    std::wstring string() {
        if (!take(L'"')) invalid();
        // Most manifest strings require no escape processing. Copy each run
        // in bulk, including the long hex payloads in prepared TLS plans.
        std::wstring result;
        while (cursor_ < text_.size()) {
            const auto start = cursor_;
            while (cursor_ < text_.size()) {
                const auto ch = text_[cursor_];
                if (ch == L'"' || ch == L'\\' || ch < 32 ||
                    (ch >= 0xd800 && ch <= 0xdfff)) break;
                ++cursor_;
            }
            result.append(text_.data() + start, cursor_ - start);
            if (cursor_ == text_.size()) break;
            wchar_t ch = text_[cursor_++];
            if (ch == L'"') return result;
            if (ch < 32) invalid();
            if (ch == L'\\') {
                if (cursor_ == text_.size()) invalid();
                ch = text_[cursor_++];
                if (ch == L'u') {
                    ch = hex();
                    if (ch >= 0xd800 && ch <= 0xdbff) {
                        if (text_.substr(cursor_, 2) != L"\\u") invalid();
                        cursor_ += 2;
                        const wchar_t low = hex();
                        if (low < 0xdc00 || low > 0xdfff) invalid();
                        result.push_back(ch);
                        ch = low;
                    } else if (ch >= 0xdc00 && ch <= 0xdfff) {
                        invalid();
                    }
                } else {
                    const auto escape = std::wstring_view(L"\"\\/bfnrt").find(ch);
                    if (escape == std::wstring_view::npos) invalid();
                    ch = L"\"\\/\b\f\n\r\t"[escape];
                }
            } else if (ch >= 0xd800 && ch <= 0xdbff) {
                if (cursor_ == text_.size()) invalid();
                const wchar_t low = text_[cursor_++];
                if (low < 0xdc00 || low > 0xdfff) invalid();
                result.push_back(ch);
                ch = low;
            } else if (ch >= 0xdc00 && ch <= 0xdfff) {
                invalid();
            }
            result.push_back(ch);
        }
        invalid();
    }

    bool digit() const {
        return cursor_ < text_.size() && text_[cursor_] >= L'0' && text_[cursor_] <= L'9';
    }

    bool take_raw(wchar_t ch) {
        if (cursor_ == text_.size() || text_[cursor_] != ch) return false;
        ++cursor_;
        return true;
    }

    void digits() {
        if (!digit()) invalid();
        do { ++cursor_; } while (digit());
    }

    double number() {
        const auto start = cursor_;
        take_raw(L'-');
        if (!take_raw(L'0')) digits();
        if (take_raw(L'.')) digits();
        if (take_raw(L'e') || take_raw(L'E')) {
            if (!take_raw(L'+')) take_raw(L'-');
            digits();
        }
        const auto token = text_.substr(start, cursor_ - start);
        const std::string ascii(token.begin(), token.end());
        double value = 0;
        const auto parsed = std::from_chars(ascii.data(), ascii.data() + ascii.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != ascii.data() + ascii.size() ||
            !std::isfinite(value)) invalid();
        return value;
    }

    Value parse(size_t depth) {
        if (depth == 128) invalid();
        whitespace();
        if (cursor_ == text_.size()) invalid();
        if (take(L'{')) {
            Value::Object result;
            if (take(L'}')) return { std::move(result) };
            for (;;) {
                auto key = string();
                if (!take(L':')) invalid();
                result.insert_or_assign(std::move(key), parse(depth + 1));
                if (take(L'}')) return { std::move(result) };
                if (!take(L',')) invalid();
                if (allow_trailing_commas_ && take(L'}')) return { std::move(result) };
            }
        }
        if (take(L'[')) {
            Value::Array result;
            if (take(L']')) return { std::move(result) };
            for (;;) {
                result.push_back(parse(depth + 1));
                if (take(L']')) return { std::move(result) };
                if (!take(L',')) invalid();
                if (allow_trailing_commas_ && take(L']')) return { std::move(result) };
            }
        }
        if (text_[cursor_] == L'"') return {string()};
        if (text_.substr(cursor_).starts_with(L"true")) {
            cursor_ += 4;
            return {true};
        }
        if (text_.substr(cursor_).starts_with(L"false")) {
            cursor_ += 5;
            return {false};
        }
        if (text_.substr(cursor_).starts_with(L"null")) {
            cursor_ += 4;
            return {nullptr};
        }
        return {number()};
    }

    std::wstring_view text_;
    bool allow_trailing_commas_;
    size_t cursor_ = 0;
};

std::wstring read_text(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        throw std::runtime_error("Cannot open JSON file");
    const auto length = input.tellg();
    if (length < 0 || static_cast<std::uintmax_t>(length) > std::string{}.max_size())
        throw std::runtime_error("Invalid JSON file size");
    input.seekg(0);
    std::string bytes(static_cast<size_t>(length), '\0');
    if (!input.read(bytes.data(), static_cast<std::streamsize>(length)))
        throw std::runtime_error("Cannot read JSON file");
    return decode_text(bytes);
}

void write_escaped_string(std::wstring& out, std::wstring_view s) {
    out.push_back(L'"');
    for (wchar_t ch : s) {
        switch (ch) {
            case L'"':  out += L"\\\""; break;
            case L'\\': out += L"\\\\"; break;
            case L'\b': out += L"\\b";  break;
            case L'\f': out += L"\\f";  break;
            case L'\n': out += L"\\n";  break;
            case L'\r': out += L"\\r";  break;
            case L'\t': out += L"\\t";  break;
            default:
                if (ch < 0x20) {
                    constexpr std::wstring_view hex = L"0123456789abcdef";
                    out += L"\\u00";
                    out += hex[ch >> 4];
                    out += hex[ch & 0xf];
                } else {
                    out += ch;
                }
                break;
        }
    }
    out.push_back(L'"');
}

void indent_line(std::wstring& out, size_t depth, std::uint8_t indent) {
    if (indent == 0)
        return;
    out.push_back(L'\n');
    if (indent == 255)
        out.append(depth, L'\t');
    else
        out.append(depth * indent, L' ');
}

void serialize_value(std::wstring& out, const Value& val, size_t depth, std::uint8_t indent);

void serialize_object(std::wstring& out, const Value::Object& obj, size_t depth, std::uint8_t indent) {
    out.push_back(L'{');
    size_t idx = 0;
    for (const auto& [k, v] : obj) {
        if (idx++ != 0)
            out.push_back(L',');
        indent_line(out, depth + 1, indent);
        write_escaped_string(out, k);
        out += indent ? L": " : L":";
        serialize_value(out, v, depth + 1, indent);
    }
    if (!obj.empty())
        indent_line(out, depth, indent);
    out.push_back(L'}');
}

void serialize_value(std::wstring& out, const Value& val, size_t depth, std::uint8_t indent) {
    if (depth == 128)
        throw std::runtime_error("JSON nesting exceeds 128 levels");
    if (std::holds_alternative<std::nullptr_t>(val.data)) {
        out += L"null";
    } else if (const auto* b = std::get_if<bool>(&val.data)) {
        out += (*b ? L"true" : L"false");
    } else if (const auto* n = std::get_if<double>(&val.data)) {
        if (!std::isfinite(*n))
            throw std::runtime_error("Cannot serialize a non-finite JSON number");
        char buf[64];
        const auto res = std::to_chars(buf, buf + sizeof(buf), *n);
        if (res.ec != std::errc{})
            throw std::runtime_error("Cannot serialize JSON number");
        out.append(buf, res.ptr);
    } else if (const auto* s = std::get_if<std::wstring>(&val.data)) {
        write_escaped_string(out, *s);
    } else if (const auto* obj = std::get_if<Value::Object>(&val.data)) {
        serialize_object(out, *obj, depth, indent);
    } else if (const auto* arr = std::get_if<Value::Array>(&val.data)) {
        out.push_back(L'[');
        for (size_t i = 0; i < arr->size(); ++i) {
            if (i != 0)
                out.push_back(L',');
            indent_line(out, depth + 1, indent);
            serialize_value(out, (*arr)[i], depth + 1, indent);
        }
        if (!arr->empty())
            indent_line(out, depth, indent);
        out.push_back(L']');
    }
}

} // namespace

Value JsonDeserializer::Deserialize(std::wstring_view text) {
    return JsonReader(text, false).read();
}

Value JsonDeserializer::Load(const std::filesystem::path& path) {
    return Deserialize(read_text(path));
}

Value JsoncDeserializer::Deserialize(std::wstring_view text) {
    return JsonReader(json_text(std::wstring(text)), true).read();
}

Value JsoncDeserializer::Load(const std::filesystem::path& path) {
    return Deserialize(read_text(path));
}

std::wstring JsonSerializer::Serialize(const Value& value, std::uint8_t indent) {
    std::wstring text;
    serialize_value(text, value, 0, indent);
    if (indent != 0)
        text.push_back(L'\n');
    return text;
}

bool JsonSerializer::Save(const std::filesystem::path& path, const Value& value, Encoding encoding,
                          std::uint8_t indent) {
    const auto bytes = encode_text(Serialize(value, indent), encoding,
        encoding != Encoding::Utf8 && encoding != Encoding::Ansi);
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output.write(bytes.data(), static_cast<std::streamsize>(bytes.size())))
        return false;
    output.close();
    return static_cast<bool>(output);
}

} // namespace winand
