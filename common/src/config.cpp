#include "config.h"

#include "json.h"

#include <stdexcept>
#include <utility>

namespace winand {
namespace {

void merge(Value::Object& parent, Value::Object child) {
    for (auto& [key, value] : child) {
        const auto previous = parent.find(key);
        auto* inherited = previous == parent.end() ? nullptr :
            std::get_if<Value::Object>(&previous->second.data);
        auto* override = std::get_if<Value::Object>(&value.data);

        if (inherited && override)
            merge(*inherited, std::move(*override));
        else
            parent.insert_or_assign(key, std::move(value));
    }
}

Value::Object load_object(const std::filesystem::path& path, std::vector<std::filesystem::path>& ancestry) {
    if (ancestry.size() >= 32)
        throw std::runtime_error("Config inheritance exceeds 32 files");
    if (std::filesystem::file_size(path) > 1024 * 1024)
        throw std::runtime_error("Invalid config size");
    auto document = JsoncDeserializer::Load(path);
    auto* object = std::get_if<Value::Object>(&document.data);
    if (!object)
        throw std::runtime_error("Config must be a JSON object");
    auto child = std::move(*object);
    const auto parent = child.find(L"parent");
    if (parent == child.end())
        return child;
    const auto* name = std::get_if<std::wstring>(&parent->second.data);
    if (!name || name->empty() || name->find(L'\0') != name->npos)
        throw std::runtime_error("Config parent must be a nonempty path string");
    const auto parent_path = path.parent_path() / std::filesystem::path(*name);
    // Stop inheritance when the next parent is already an ancestor.
    for (const auto& ancestor : ancestry) {
        std::error_code ec;
        if (std::filesystem::equivalent(ancestor, parent_path, ec))
            return child;
        if (ec)
            throw std::filesystem::filesystem_error("Cannot compare config paths", ancestor, parent_path, ec);
    }
    child.erase(parent);
    ancestry.push_back(path);
    auto inherited = load_object(parent_path, ancestry);
    ancestry.pop_back();
    merge(inherited, std::move(child));
    return inherited;
}

} // namespace

std::optional<Value> load_config(const std::filesystem::path& path, std::wstring* error) {
    if (error) error->clear();
    try {
        std::vector<std::filesystem::path> ancestry;
        return Value{load_object(path, ancestry)};
    } catch (const std::runtime_error& failure) {
        if (error) *error = decode_text(failure.what());
        return std::nullopt;
    }
}

} // namespace winand
