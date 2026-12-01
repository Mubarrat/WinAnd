#include "dap_framing.h"

#include <charconv>
#include <stdexcept>

namespace winand::devtools {
namespace {
constexpr size_t max_header = 4096;
}

bool DapFraming::Append(std::string_view bytes) {
    if (invalid_ || bytes.size() > max_payload + max_header + 4096 - pending_.size()) {
        invalid_ = true;
        return false;
    }
    pending_.append(bytes);
    return true;
}

InputState DapFraming::Next(std::string& payload) {
    if (invalid_) return InputState::Invalid;
    const auto fail = [&] { invalid_ = true; return InputState::Invalid; };
    const auto split = pending_.find("\r\n\r\n");
    if (split == pending_.npos) return pending_.size() < max_header ? InputState::Waiting : fail();
    if (split >= max_header) return fail();
    constexpr std::string_view prefix = "Content-Length:";
    size_t length = 0;
    std::string_view headers(pending_.data(), split + 2);
    while (!headers.empty()) {
        const auto end = headers.find("\r\n");
        if (end == headers.npos) return fail();
        auto line = headers.substr(0, end);
        headers.remove_prefix(end + 2);
        if (!line.starts_with(prefix)) continue;
        if (length) return fail();
        line.remove_prefix(prefix.size());
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
        const auto parsed = std::from_chars(line.data(), line.data() + line.size(), length);
        if (parsed.ec != std::errc{} || parsed.ptr != line.data() + line.size() || !length || length > max_payload) return fail();
    }
    if (!length) return fail();
    const auto body = split + 4;
    if (pending_.size() - body < length) return InputState::Waiting;
    payload.assign(pending_.data() + body, length);
    pending_.erase(0, body + length);
    return InputState::Ready;
}

std::string DapFraming::Encode(std::string_view payload) {
    if (payload.empty() || payload.size() > max_output) throw std::runtime_error("Invalid DAP payload length.");
    return "Content-Length: " + std::to_string(payload.size()) + "\r\n\r\n" + std::string(payload);
}

} // namespace winand::devtools
