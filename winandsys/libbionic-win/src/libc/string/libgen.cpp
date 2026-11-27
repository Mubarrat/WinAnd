#include "libc/libgen.h"

#include <cstring>
#include <string_view>
#include "libc/errno.h"

namespace {

std::string_view without_trailing_slashes(const char* path) {
    std::string_view text = path ? path : "";
    const auto last = text.find_last_not_of('/');
    if (last == text.npos) return text.empty() ? "." : "/";
    return text.substr(0, last + 1);
}

char* save_component(std::string_view text, char (&buffer)[4096], int error) {
    if (text.size() >= sizeof(buffer)) {
        errno = error;
        return nullptr;
    }
    std::memcpy(buffer, text.data(), text.size());
    buffer[text.size()] = '\0';
    return buffer;
}

} // namespace

char* basename(const char* path) {
    static thread_local char buffer[4096];
    const auto text = without_trailing_slashes(path);
    const auto slash = text.rfind('/');
    const auto component = slash == text.npos || text == "/" ? text : text.substr(slash + 1);
    return save_component(component, buffer, 34);
}

char* dirname(const char* path) {
    static thread_local char buffer[4096];
    const auto text = without_trailing_slashes(path);
    const auto slash = text.rfind('/');
    if (slash == text.npos) return save_component(".", buffer, 36);
    const auto last = text.substr(0, slash).find_last_not_of('/');
    return save_component(last == text.npos ? "/" : text.substr(0, last + 1), buffer, 36);
}
