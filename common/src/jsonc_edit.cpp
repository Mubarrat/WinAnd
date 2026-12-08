#include "jsonc_edit.h"

#include "json.h"

#include <algorithm>
#include <stdexcept>
#include <utility>
#include <vector>

namespace winand {
namespace {

enum class NodeKind { object, array, scalar };

struct Node;

struct Member {
    std::wstring key;
    size_t key_begin = 0;
    size_t key_end = 0;
    Node* value_ptr = nullptr;
};

struct Node {
    NodeKind kind = NodeKind::scalar;
    size_t begin = 0;
    size_t end = 0;
    size_t key_begin = 0;
    size_t depth = 0;
    std::vector<Node> elements;
    std::vector<std::pair<std::wstring, Node>> members;
};

class SyntaxTree {
public:
    explicit SyntaxTree(std::wstring_view source) : source_(source) {}

    Node Parse() {
        Node root = ValueNode(0);
        Trivia();
        if (cursor_ != source_.size()) Invalid();
        if (root.kind != NodeKind::object)
            throw std::runtime_error("App JSONC root must be an object");
        return root;
    }

private:
    [[noreturn]] void Invalid() const {
        throw std::runtime_error("Invalid JSONC syntax tree at character " +
                                 std::to_string(cursor_ + 1));
    }

    void Trivia() {
        for (;;) {
            while (cursor_ < source_.size() &&
                   (source_[cursor_] == L' ' || source_[cursor_] == L'\t' ||
                    source_[cursor_] == L'\r' || source_[cursor_] == L'\n'))
                ++cursor_;
            if (source_.substr(cursor_, 2) == L"//") {
                cursor_ += 2;
                while (cursor_ < source_.size() && source_[cursor_] != L'\r' &&
                       source_[cursor_] != L'\n')
                    ++cursor_;
                continue;
            }
            if (source_.substr(cursor_, 2) == L"/*") {
                const auto end = source_.find(L"*/", cursor_ + 2);
                if (end == source_.npos) Invalid();
                cursor_ = end + 2;
                continue;
            }
            return;
        }
    }

    bool Take(wchar_t expected) {
        Trivia();
        if (cursor_ == source_.size() || source_[cursor_] != expected) return false;
        ++cursor_;
        return true;
    }

    std::pair<std::wstring, std::pair<size_t, size_t>> String() {
        Trivia();
        const size_t begin = cursor_;
        if (cursor_ == source_.size() || source_[cursor_] != L'"') Invalid();
        ++cursor_;
        bool escaped = false;
        while (cursor_ < source_.size()) {
            const wchar_t ch = source_[cursor_++];
            if (escaped) {
                escaped = false;
            } else if (ch == L'\\') {
                escaped = true;
            } else if (ch == L'"') {
                const auto parsed = JsonDeserializer::Deserialize(source_.substr(begin, cursor_ - begin));
                const auto* value = std::get_if<std::wstring>(&parsed.data);
                if (!value) Invalid();
                return {*value, {begin, cursor_}};
            }
        }
        Invalid();
    }

    Node ValueNode(size_t depth) {
        Trivia();
        if (cursor_ == source_.size()) Invalid();
        Node node;
        node.begin = cursor_;
        node.depth = depth;
        if (Take(L'{')) {
            node.kind = NodeKind::object;
            if (Take(L'}')) {
                node.end = cursor_;
                return node;
            }
            for (;;) {
                auto [key, span] = String();
                if (!Take(L':')) Invalid();
                auto child = ValueNode(depth + 1);
                child.key_begin = span.first;
                node.members.emplace_back(std::move(key), std::move(child));
                if (Take(L'}')) break;
                if (!Take(L',')) Invalid();
                if (Take(L'}')) break;
            }
            node.end = cursor_;
            return node;
        }
        if (Take(L'[')) {
            node.kind = NodeKind::array;
            if (Take(L']')) {
                node.end = cursor_;
                return node;
            }
            for (;;) {
                node.elements.push_back(ValueNode(depth + 1));
                if (Take(L']')) break;
                if (!Take(L',')) Invalid();
                if (Take(L']')) break;
            }
            node.end = cursor_;
            return node;
        }
        if (source_[cursor_] == L'"') {
            (void)String();
            node.end = cursor_;
            return node;
        }
        while (cursor_ < source_.size() && source_[cursor_] != L',' &&
               source_[cursor_] != L']' && source_[cursor_] != L'}' &&
               source_[cursor_] != L' ' && source_[cursor_] != L'\t' &&
               source_[cursor_] != L'\r' && source_[cursor_] != L'\n' &&
               source_.substr(cursor_, 2) != L"//" &&
               source_.substr(cursor_, 2) != L"/*")
            ++cursor_;
        if (cursor_ == node.begin) Invalid();
        node.end = cursor_;
        return node;
    }

    std::wstring_view source_;
    size_t cursor_ = 0;
};

size_t SkipWhitespaceBack(std::wstring_view source, size_t position) {
    while (position && (source[position - 1] == L' ' || source[position - 1] == L'\t' ||
                        source[position - 1] == L'\r' || source[position - 1] == L'\n'))
        --position;
    return position;
}

size_t SkipTriviaForward(std::wstring_view source, size_t position) {
    for (;;) {
        while (position < source.size() &&
               (source[position] == L' ' || source[position] == L'\t' ||
                source[position] == L'\r' || source[position] == L'\n'))
            ++position;
        if (source.substr(position, 2) == L"//") {
            position += 2;
            while (position < source.size() && source[position] != L'\r' &&
                   source[position] != L'\n')
                ++position;
            continue;
        }
        if (source.substr(position, 2) == L"/*") {
            const auto end = source.find(L"*/", position + 2);
            if (end == source.npos) return source.size();
            position = end + 2;
            continue;
        }
        return position;
    }
}

std::wstring_view LineIndent(std::wstring_view source, size_t position) {
    const size_t line = source.find_last_of(L"\r\n", position == 0 ? 0 : position - 1);
    const size_t start = line == source.npos ? 0 : line + 1;
    size_t end = start;
    while (end < position && (source[end] == L' ' || source[end] == L'\t')) ++end;
    if (end != position) return {};
    return source.substr(start, end - start);
}

std::wstring Newline(std::wstring_view source) {
    const auto position = source.find(L'\n');
    if (position != source.npos && position && source[position - 1] == L'\r') return L"\r\n";
    return L"\n";
}

std::wstring IndentUnit(std::wstring_view source, const Node& root) {
    const auto root_indent = LineIndent(source, root.begin);
    std::vector<const Node*> pending{&root};
    while (!pending.empty()) {
        const Node* node = pending.back();
        pending.pop_back();
        for (const auto& [key, child] : node->members) {
            (void)key;
            const size_t line_start = source.find_last_of(L"\r\n",
                child.key_begin ? child.key_begin - 1 : 0);
            const size_t start = line_start == source.npos ? 0 : line_start + 1;
            size_t end = start;
            while (end < child.key_begin && (source[end] == L' ' || source[end] == L'\t')) ++end;
            if (end == child.key_begin && child.depth && child.depth <= 64) {
                const auto indent = source.substr(start, end - start);
                if (indent.starts_with(root_indent) && indent.size() > root_indent.size()) {
                    const auto relative = indent.substr(root_indent.size());
                    if (relative.find_first_not_of(L'\t') == std::wstring_view::npos)
                        return L"\t";
                    if (relative.find_first_not_of(L' ') == std::wstring_view::npos &&
                        relative.size() % child.depth == 0)
                        return std::wstring(relative.substr(0, relative.size() / child.depth));
                }
            }
            pending.push_back(&child);
        }
        for (const auto& child : node->elements) pending.push_back(&child);
    }
    return L"\t";
}

std::wstring ChildIndent(std::wstring_view source, const Node& root, const Node& object) {
    if (!object.members.empty()) {
        const auto& first = object.members.front().second;
        const size_t key_position = first.key_begin;
        if (key_position < first.begin) {
            const size_t line_start = source.find_last_of(L"\r\n", key_position ? key_position - 1 : 0);
            const size_t start = line_start == source.npos ? 0 : line_start + 1;
            size_t end = start;
            while (end < key_position && (source[end] == L' ' || source[end] == L'\t')) ++end;
            if (end == key_position) return std::wstring(source.substr(start, end - start));
        }
    }

    const auto unit = IndentUnit(source, root);
    std::wstring result(LineIndent(source, root.begin));
    for (size_t level = 0; level <= object.depth; ++level) result += unit;
    return result;
}

std::wstring KeyText(std::wstring_view key) {
    Value value{std::wstring(key)};
    return JsonSerializer::Serialize(value, 0);
}

std::wstring AddMember(std::wstring_view source, const Node& root, const Node& object,
                       std::wstring_view key, std::wstring_view value) {
    const size_t close = object.end - 1;
    const size_t suffix = SkipWhitespaceBack(source, close);
    const auto child_indent = ChildIndent(source, root, object);
    const auto newline = Newline(source);
    std::wstring tail(source.substr(suffix, close - suffix));
    if (tail.find_first_of(L"\r\n") == std::wstring::npos) {
        const auto parent_indent = LineIndent(source, object.begin);
        tail = newline + std::wstring(parent_indent);
    }

    std::wstring result(source);
    bool add_comma = false;
    if (!object.members.empty()) {
        const auto& last = object.members.back().second;
        const size_t next = SkipTriviaForward(source, last.end);
        if (next >= source.size() || source[next] != L',') {
            result.insert(last.end, 1, L',');
            add_comma = last.end <= suffix;
        }
    }
    const size_t adjusted_suffix = suffix + (add_comma ? 1 : 0);
    const std::wstring member = newline + child_indent + KeyText(key) + L": " + std::wstring(value) + tail;
    result.replace(adjusted_suffix, tail.size(), member);
    return result;
}

} // namespace

std::optional<std::wstring> set_jsonc_string_value(std::wstring_view document,
                                                   Value::PathSpan path,
                                                   std::wstring_view value,
                                                   std::wstring* error) {
    if (error) error->clear();
    try {
        if (path.empty()) throw std::runtime_error("JSONC update path cannot be empty");
        (void)JsoncDeserializer::Deserialize(document);
        std::wstring current(document);
        for (size_t depth = 0; depth < path.size(); ++depth) {
            auto root = SyntaxTree(current).Parse();
            Node* node = &root;
            bool missing = false;
            for (size_t index = 0; index <= depth; ++index) {
                if (node->kind != NodeKind::object)
                    throw std::runtime_error("JSONC update path crosses a non-object value");
                Node* found = nullptr;
                size_t matches = 0;
                for (auto& [key, child] : node->members) {
                    if (key == path[index]) {
                        found = &child;
                        ++matches;
                    }
                }
                if (matches > 1)
                    throw std::runtime_error("JSONC update path contains a duplicate object key");
                if (!found) {
                    const std::wstring encoded = JsonSerializer::Serialize(Value{std::wstring(value)}, 0);
                    current = AddMember(current, root, *node, path[index],
                        index == path.size() - 1 ? std::wstring_view(encoded) : std::wstring_view(L"{}"));
                    missing = true;
                    break;
                }
                if (index == path.size() - 1) {
                    const std::wstring encoded = JsonSerializer::Serialize(Value{std::wstring(value)}, 0);
                    current.replace(found->begin, found->end - found->begin, encoded);
                    missing = true;
                    break;
                }
                node = found;
            }
            if (depth + 1 == path.size()) return current;
            if (!missing) continue;
        }
        return current;
    } catch (const std::exception& failure) {
        if (error) *error = decode_text(failure.what());
        return std::nullopt;
    }
}

} // namespace winand
