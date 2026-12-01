#pragma once

#include <string>
#include <string_view>
#include <functional>
#include <optional>

namespace winand::devtools {

// Only structured diagnostic records at a line boundary are intercepted.
// Ordinary output is streamed immediately, including partial lines/prompts.
// A record may be split across arbitrary DAP output events.
class ConsoleOutput {
public:
    using Format = std::function<std::optional<std::wstring>(std::wstring_view)>;
    std::wstring Append(std::wstring_view text, const Format& format) {
        std::wstring output;
        for (const auto ch : text) {
            if (line_start_) {
                pending_ += ch;
                if (pending_.size() <= prefix.size() && !prefix.starts_with(pending_)) {
                    output += pending_; pending_.clear(); line_start_ = ch == L'\n';
                } else if (ch == L'\n' || pending_.size() > 65536) {
                    if (pending_.starts_with(prefix) && ch == L'\n') {
                        auto json = std::wstring_view(pending_).substr(prefix.size());
                        json.remove_suffix(1);
                        if (json.ends_with(L'\r')) json.remove_suffix(1);
                        if (const auto readable = format(json)) output += *readable + L'\n';
                        else output += pending_;
                    } else output += pending_;
                    pending_.clear(); line_start_ = ch == L'\n';
                }
            } else {
                output += ch;
                line_start_ = ch == L'\n';
            }
        }
        return output;
    }
    std::wstring Flush() { line_start_ = true; auto result = std::move(pending_); pending_.clear(); return result; }
private:
    static constexpr std::wstring_view prefix = L"WINAND_DIAGNOSTIC ";
    bool line_start_ = true;
    std::wstring pending_;
};

} // namespace winand::devtools
