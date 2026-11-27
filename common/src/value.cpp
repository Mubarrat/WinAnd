#include "value.h"

#include "json.h"

#include <limits>
#include <utility>

namespace winand {
namespace {

template<class T>
std::optional<T> lookup_as(const Value& root, Value::PathSpan path) {
    const auto* value = root.lookup(path);
    if (!value) return std::nullopt;
    if (const auto* typed = std::get_if<T>(&value->data)) return *typed;
    return std::nullopt;
}

void set_nested_string(Value::Object& root, std::span<const std::wstring_view> path, std::wstring value) {
    if (path.empty()) return;
    Value::Object* curr = &root;
    for (size_t i = 0; i + 1 < path.size(); ++i) {
        auto& child = (*curr)[std::wstring(path[i])];
        if (!std::holds_alternative<Value::Object>(child.data)) {
            child.data = Value::Object{};
        }
        curr = &std::get<Value::Object>(child.data);
    }
    (*curr)[std::wstring(path.back())] = Value{std::move(value)};
}

} // namespace

const Value* Value::lookup(PathSpan path) const {
    const Value* value = this;
    for (const auto key : path) {
        if (const auto* object = std::get_if<Object>(&value->data)) {
            const auto entry = object->find(key);
            if (entry == object->end()) return nullptr;
            value = &entry->second;
        } else if (const auto* array = std::get_if<Array>(&value->data)) {
            if (key.empty()) return nullptr;
            size_t index = 0;
            for (const wchar_t ch : key) {
                if (ch < L'0' || ch > L'9') return nullptr;
                const auto digit = static_cast<size_t>(ch - L'0');
                if (index > ((std::numeric_limits<size_t>::max)() - digit) / 10)
                    return nullptr;
                index = index * 10 + digit;
            }
            if (index >= array->size()) return nullptr;
            value = &(*array)[index];
        } else {
            return nullptr;
        }
    }
    return value;
}

const Value* Value::lookup(PathInit path) const {
    return lookup(PathSpan(path.begin(), path.size()));
}

Value Value::deserializeJson(std::wstring_view text) {
    return JsonDeserializer::Deserialize(text);
}

Value Value::deserializeJsonc(std::wstring_view text) {
    return JsoncDeserializer::Deserialize(text);
}

std::wstring Value::serialize(std::uint8_t indent) const {
    return JsonSerializer::Serialize(*this, indent);
}

std::optional<std::wstring> Value::string(PathSpan path) const {
    return lookup_as<std::wstring>(*this, path);
}

std::optional<bool> Value::boolean(PathSpan path) const {
    return lookup_as<bool>(*this, path);
}

std::optional<double> Value::number(PathSpan path) const {
    return lookup_as<double>(*this, path);
}

std::optional<size_t> Value::array_size(PathSpan path) const {
    const Value* value = lookup(path);
    if (!value) return std::nullopt;
    if (const auto* arr = std::get_if<Value::Array>(&value->data)) return arr->size();
    return std::nullopt;
}

std::vector<std::wstring> Value::object_keys(PathSpan path) const {
    std::vector<std::wstring> keys;
    const auto* value = lookup(path);
    const auto* obj = value ? std::get_if<Object>(&value->data) : nullptr;

    if (obj) {
        keys.reserve(obj->size());
        for (const auto& [k, _] : *obj) keys.push_back(k);
    }
    return keys;
}

std::optional<std::wstring> Value::string(PathInit path) const
{
    return string(PathSpan(path.begin(), path.size()));
}

std::optional<bool> Value::boolean(PathInit path) const
{
    return boolean(PathSpan(path.begin(), path.size()));
}

std::optional<double> Value::number(PathInit path) const
{
    return number(PathSpan(path.begin(), path.size()));
}

std::optional<size_t> Value::array_size(PathInit path) const
{
    return array_size(PathSpan(path.begin(), path.size()));
}

std::vector<std::wstring> Value::object_keys(PathInit path) const
{
    return object_keys(PathSpan(path.begin(), path.size()));
}

Value Value::with_string(PathSpan path, std::wstring value) const {
    auto next = *this;
    if (!path.empty()) {
        if (!std::holds_alternative<Object>(next.data))
            next.data = Object{};
        set_nested_string(std::get<Object>(next.data), path, std::move(value));
    }
    return next;
}

Value Value::with_string(PathInit path, std::wstring value) const {
    return with_string(PathSpan(path.begin(), path.size()), std::move(value));
}

} // namespace winand
