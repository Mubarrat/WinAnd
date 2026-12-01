#pragma once

#include <string>
#include <string_view>

namespace winand::devtools {

enum class InputState { Ready, Waiting, End, Invalid };

class DapFraming {
public:
    static constexpr size_t max_payload = 1024 * 1024;
    static constexpr size_t max_output = 16 * 1024 * 1024;
    bool Append(std::string_view bytes);
    InputState Next(std::string& payload);
    bool Empty() const noexcept { return pending_.empty(); }
    static std::string Encode(std::string_view payload);
private:
    std::string pending_;
    bool invalid_ = false;
};

} // namespace winand::devtools
