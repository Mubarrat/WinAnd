#pragma once
#include <charconv>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace winand::runtime {
inline std::optional<std::string> DebuggerJdwpOptions() {
    const char* env = std::getenv("WINAND_ART_JDWP_CONNECT");
    if (!env || !*env) return {};
    std::string_view endpoint(env), prefix("127.0.0.1:");
    if (!endpoint.starts_with(prefix)) throw std::runtime_error("Invalid private debugger endpoint");
    auto port = endpoint.substr(prefix.size());
    unsigned number = 0;
    auto result = std::from_chars(port.data(), port.data()+port.size(), number);
    if (result.ec != std::errc{} || result.ptr != port.data()+port.size() || !number || number > 65535) throw std::runtime_error("Invalid private debugger port");
    return "transport=dt_socket,server=n,suspend=y,address=" + std::string(endpoint);
}
}
