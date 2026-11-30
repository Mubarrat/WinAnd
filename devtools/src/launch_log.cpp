#include "launch_log.h"

#include "encoding.h"

#include <fstream>
#include <stdexcept>

namespace winand::devtools {

std::wstring ReadLaunchLog(const std::filesystem::path& path) {
    constexpr std::size_t max_bytes = 8 * 1024 * 1024;
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Could not open the selected log.");

    std::string bytes(max_bytes + 1, '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (input.bad()) throw std::runtime_error("Could not read the selected log.");
    if (input.gcount() > static_cast<std::streamsize>(max_bytes))
        throw std::runtime_error("The selected log exceeds 8 MiB.");
    bytes.resize(static_cast<std::size_t>(input.gcount()));

    const auto decoded = winand::decode_text(bytes);
    std::wstring lines;
    lines.reserve(decoded.size());
    for (std::size_t i = 0; i < decoded.size(); ++i) {
        if (decoded[i] == L'\r') {
            if (i + 1 < decoded.size() && decoded[i + 1] == L'\n') ++i;
            lines += L"\r\n";
        } else if (decoded[i] == L'\n') {
            lines += L"\r\n";
        } else {
            lines += decoded[i] ? decoded[i] : L'\uFFFD';
        }
    }
    return lines;
}

namespace {

std::wstring_view LaunchStage(std::wstring_view message) noexcept {
    if (message.find(L"Android Activity startup is unavailable.") != message.npos)
        return L"Activity launch";
    if (message.starts_with(L"ART probe: calling registerFrameworkNatives"))
        return L"Framework binding";
    if (message.starts_with(L"ART probe: calling JNI_CreateJavaVM") ||
        message.starts_with(L"ART JNI_CreateJavaVM returned ") ||
        message.starts_with(L"ART JNI_CreateJavaVM succeeded."))
        return L"ART initialization";
    if (message.starts_with(L"ART probe: loading staged ELF") ||
        message.starts_with(L"ART probe: initializing libandroid_runtime.so") ||
        message.starts_with(L"ART probe: libandroid_runtime.so initializers returned") ||
        message.starts_with(L"Unresolved ELF symbols (") ||
        message.starts_with(L"ART could not be loaded:") ||
        message.starts_with(L"The staged Android image is missing library dependencies:"))
        return L"ELF loading";
    return {};
}

} // namespace

LaunchCapture AnalyzeLaunchLog(std::wstring_view text) {
    LaunchCapture capture;
    for (std::size_t line = 1; !text.empty(); ++line) {
        const auto end = text.find_first_of(L"\r\n");
        const auto message = text.substr(0, end);
        const auto first = message.find_first_not_of(L" \t");
        if (first != message.npos) {
            const auto content = message.substr(first);
            const bool failure = content.starts_with(L"Unresolved ELF symbols (") ||
                content.starts_with(L"ART could not be loaded:") ||
                content.starts_with(L"ART JNI_CreateJavaVM returned ") ||
                content.starts_with(L"The staged Android image is missing library dependencies:") ||
                content.find(L"Android Activity startup is unavailable.") != content.npos;
            if (failure && !capture.first_failure) capture.first_failure = capture.events.size();
            capture.events.push_back({line, std::wstring(message), LaunchStage(content), failure});
        }
        if (end == text.npos) break;
        const bool crlf = text.substr(end).starts_with(L"\r\n");
        text.remove_prefix(end + (crlf ? 2 : 1));
    }
    return capture;
}

} // namespace winand::devtools
