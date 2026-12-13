#include "libc/stdio.h"
#include "libc/errno.h"
#include "libc/wchar.h"

#include <cstdint>
#include <cstring>
#include <string>

extern "C" {
extern bionic_stream* bionic_stdin;
extern bionic_stream* bionic_stdout;
BIONIC_API int bionic_vsscanf(const char* input, const char* pattern, const void* args);
BIONIC_API int bionic_vfscanf(bionic_stream* stream, const char* pattern, const void* args);
BIONIC_API int bionic_vswprintf(int32_t* out, size_t size, const int32_t* text, const void* args);
BIONIC_API int bionic_vsnprintf(char* out, size_t size, const char* text, const void* args);
BIONIC_API size_t bionic_fwrite(const void* data, size_t size, size_t count, bionic_stream* stream);
}

namespace {

std::string narrow(const int32_t* wide) {
    if (!wide) return {};
    bionic_mbstate_t state{};
    const bionic_wchar_t* cursor = reinterpret_cast<const bionic_wchar_t*>(wide);
    const size_t bytes = bionic_wcsrtombs(nullptr, &cursor, 0, &state);
    if (bytes == static_cast<size_t>(-1)) return {};
    std::string result(bytes + 1, '\0');
    const bionic_wchar_t* again = reinterpret_cast<const bionic_wchar_t*>(wide);
    bionic_mbstate_t reset{};
    if (bionic_wcsrtombs(result.data(), &again, result.size(), &reset) == static_cast<size_t>(-1))
        return {};
    result.resize(bytes);
    return result;
}

} // namespace

extern "C" BIONIC_CALL int bionic_vfwprintf(bionic_stream* stream, const int32_t* format, const void* args) {
    const std::string pattern = narrow(format);
    if (pattern.empty() && format && *format) { errno = 84; return -1; }
    char buffer[4096];
    const int written = bionic_vsnprintf(buffer, sizeof(buffer), pattern.c_str(), args);
    if (written < 0) return -1;
    if (static_cast<size_t>(written) < sizeof(buffer))
        return bionic_fwrite(buffer, 1, static_cast<size_t>(written), stream) == static_cast<size_t>(written) ? written : -1;
    std::string large(static_cast<size_t>(written) + 1, '\0');
    if (bionic_vsnprintf(large.data(), large.size(), pattern.c_str(), args) < 0) return -1;
    return bionic_fwrite(large.data(), 1, large.size() - 1, stream) == large.size() - 1 ? written : -1;
}

extern "C" BIONIC_CALL int bionic_vwprintf(const int32_t* format, const void* args) {
    return bionic_vfwprintf(bionic_stdout, format, args);
}

extern "C" BIONIC_CALL int bionic_vswscanf(const int32_t* input, const int32_t* format, const void* args) {
    const std::string text = narrow(input);
    const std::string pattern = narrow(format);
    return bionic_vsscanf(text.c_str(), pattern.c_str(), args);
}

extern "C" BIONIC_CALL int bionic_vscanf_impl(const char* pattern, const void* args) {
    return bionic_vfscanf(bionic_stdin, pattern, args);
}

extern "C" BIONIC_CALL int bionic_vfwscanf(bionic_stream* stream, const int32_t* format, const void* args) {
    const std::string pattern = narrow(format);
    return bionic_vfscanf(stream, pattern.c_str(), args);
}

extern "C" BIONIC_CALL int bionic_vwscanf(const int32_t* format, const void* args) {
    return bionic_vfwscanf(bionic_stdin, format, args);
}
