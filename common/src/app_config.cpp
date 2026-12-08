#include "app_config.h"

#include "config.h"
#include "encoding.h"
#include "json.h"
#include "jsonc_edit.h"

#include <windows.h>

#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace winand {
namespace {

std::vector<std::filesystem::path> ManualConfigPaths(
    const std::filesystem::path& executable,
    const std::filesystem::path& working_directory) {
    namespace fs = std::filesystem;
    const auto working = working_directory.empty() ? fs::current_path() : working_directory;
    const auto executable_directory = executable.parent_path();
    const auto config_name = executable.filename().wstring() + L".winand.jsonc";
    std::vector<fs::path> paths;

    std::error_code error;
    const bool same_directory = fs::equivalent(working, executable_directory, error);
    if (error)
        throw fs::filesystem_error("Cannot compare app config directories",
                                   working, executable_directory, error);
    if (!same_directory) paths.push_back(working / config_name);
    paths.push_back(executable_directory / config_name);
    return paths;
}

std::optional<std::filesystem::path> FindExisting(
    const std::vector<std::filesystem::path>& candidates) {
    for (const auto& file : candidates) {
        std::error_code error;
        const bool exists = std::filesystem::exists(file, error);
        if (error)
            throw std::filesystem::filesystem_error("Cannot access app config", file, error);
        if (exists) return file;
    }
    return std::nullopt;
}

std::string ReadBytes(const std::filesystem::path& file) {
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("Cannot open app config");
    const auto length = input.tellg();
    if (length < 0 || static_cast<std::uintmax_t>(length) > 1024 * 1024)
        throw std::runtime_error("App config exceeds 1 MiB or has an invalid size");
    input.seekg(0);
    std::string bytes(static_cast<size_t>(length), '\0');
    if (!bytes.empty() && !input.read(bytes.data(), static_cast<std::streamsize>(length)))
        throw std::runtime_error("Cannot read app config");
    return bytes;
}

bool HasBom(std::string_view bytes, Encoding encoding) {
    switch (encoding) {
    case Encoding::Utf8: return bytes.starts_with("\xEF\xBB\xBF");
    case Encoding::Utf16LE: return bytes.starts_with("\xFF\xFE");
    case Encoding::Utf16BE: return bytes.starts_with("\xFE\xFF");
    case Encoding::Utf32LE: return bytes.starts_with("\xFF\xFE\0\0");
    case Encoding::Utf32BE: return bytes.starts_with("\0\0\xFE\xFF");
    case Encoding::Ansi: return false;
    }
    return false;
}

bool Publish(const std::filesystem::path& file, std::string_view bytes) {
    auto temporary = file;
    temporary += L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(GetCurrentThreadId()) + L"." + std::to_wstring(GetTickCount64());
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output || !output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()))) {
            output.close();
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            return false;
        }
        output.close();
        if (!output) {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            return false;
        }
    }
    if (MoveFileExW(temporary.c_str(), file.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    return false;
}

} // namespace

std::wstring default_app_config_text() {
    return
        L"{\n"
        L"\t// Set this to the folder containing winand_runtime.dll.\n"
        L"\t\"runtime\": {\n"
        L"\t\t// \"winandsys\": \"C:/Path/To/WinAndSys\"\n"
        L"\t},\n"
        L"\t// GPU is preferred; use software if the app should not select a GPU backend.\n"
        L"\t\"graphics\": {\n"
        L"\t\t\"renderer\": \"gpu\"\n"
        L"\t}\n"
        L"}\n";
}

std::optional<Value> load_app_config(const std::filesystem::path& executable,
                                     const std::filesystem::path& working_directory,
                                     std::wstring* error,
                                     const std::filesystem::path& explicit_config) {
    if (error) error->clear();
    try {
        if (!explicit_config.empty()) {
            std::error_code filesystem_error;
            const auto file = std::filesystem::absolute(explicit_config, filesystem_error);
            if (filesystem_error)
                throw std::filesystem::filesystem_error("Cannot resolve explicit app config",
                                                         explicit_config, filesystem_error);
            if (!std::filesystem::is_regular_file(file, filesystem_error) || filesystem_error)
                throw std::runtime_error("Explicit app config path is not a readable file: " +
                                         encode_text(file.wstring(), Encoding::Utf8));
            std::wstring parse_error;
            const auto value = load_config(file, &parse_error);
            if (!value)
                throw std::runtime_error("Cannot read explicit app config '" +
                    encode_text(file.wstring(), Encoding::Utf8) + "': " +
                    encode_text(parse_error, Encoding::Utf8));
            return value;
        }
        const auto file = FindExisting(ManualConfigPaths(executable, working_directory));
        if (!file) return Value{Value::Object{}};
        std::wstring parse_error;
        const auto value = load_config(*file, &parse_error);
        if (!value)
            throw std::runtime_error("Cannot read app config '" +
                encode_text(file->wstring(), Encoding::Utf8) + "': " +
                encode_text(parse_error, Encoding::Utf8));
        return value;
    } catch (const std::exception& failure) {
        if (error) *error = decode_text(failure.what());
        return std::nullopt;
    }
}

bool save_app_config_string(const std::filesystem::path& config_file,
                            Value::PathSpan path,
                            std::wstring_view value,
                            std::wstring* error) {
    if (error) error->clear();
    try {
        std::wstring source = L"{\n}\n";
        Encoding encoding = Encoding::Utf8;
        bool bom = false;
        std::error_code filesystem_error;
        const bool exists = std::filesystem::exists(config_file, filesystem_error);
        if (filesystem_error)
            throw std::filesystem::filesystem_error("Cannot access app config", config_file,
                                                     filesystem_error);
        if (exists) {
            const auto bytes = ReadBytes(config_file);
            encoding = detect_encoding(bytes);
            bom = HasBom(bytes, encoding);
            source = decode_text(bytes, encoding);
        }

        std::optional<std::wstring> updated;
        if (exists) {
            updated = set_jsonc_string_value(source, path, value, error);
            if (!updated)
                throw std::runtime_error(error && !error->empty()
                    ? encode_text(*error, Encoding::Utf8) : "Cannot update app JSONC");
        } else {
            std::vector<std::wstring> keys;
            keys.reserve(path.size());
            for (const auto part : path) keys.emplace_back(part);
            if (keys.empty()) throw std::runtime_error("App config update path cannot be empty");
            Value nested{std::wstring(value)};
            for (auto it = keys.rbegin(); it != keys.rend(); ++it)
                nested = Value{Value::Object{{*it, std::move(nested)}}};
            updated = JsonSerializer::Serialize(nested, 255);
        }

        const auto bytes = encode_text(*updated, encoding, bom);
        if (!Publish(config_file, bytes))
            throw std::runtime_error("Cannot atomically save app JSONC config");
        return true;
    } catch (const std::exception& failure) {
        if (error && error->empty()) *error = decode_text(failure.what());
        return false;
    }
}

} // namespace winand
