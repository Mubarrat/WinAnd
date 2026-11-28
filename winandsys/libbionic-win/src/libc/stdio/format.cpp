#include "libc/stdio.h"
#include "libc/malloc.h"
#include "libc/string.h"
#include "libc/stdlib.h"
#include "libc/syslog.h"

#include <Windows.h>
#include <algorithm>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <type_traits>

#include "libc/errno.h"

namespace {

// Linux x86-64 SysV va_list. Windows va_list has a different representation.
struct GuestArguments {
    uint32_t gp_offset;
    uint32_t fp_offset;
    const char* overflow;
    const char* registers;

    template <typename T>
    T next() {
        constexpr bool floating = std::is_same_v<T, double>;
        auto& offset = floating ? fp_offset : gp_offset;
        constexpr uint32_t limit = floating ? 176 : 48;
        constexpr uint32_t stride = floating ? 16 : 8;
        const char* source;
        if (offset <= limit - stride) {
            source = registers + offset;
            offset += stride;
        } else {
            source = overflow;
            overflow += 8;
        }
        T value;
        std::memcpy(&value, source, sizeof(value));
        return value;
    }
};
static_assert(sizeof(GuestArguments) == 24);

std::mutex log_mutex;
char log_ident[128]{};
int log_options = 0;
int log_facility = LOG_USER;
int log_mask = 0xff;

struct Output {
    char* data;
    size_t capacity;
    size_t length = 0;

    size_t remaining() const { return length < capacity ? capacity - length : 0; }

    bool literal(char ch) {
        if (length == INT_MAX) return false;
        if (remaining() > 1) data[length] = ch;
        ++length;
        return true;
    }
};

struct Spec {
    char format[64]{};
    size_t size = 0;
    int width = 0;
    int precision = 0;
    bool width_arg = false;
    bool precision_arg = false;

    bool add(char ch) {
        if (size == sizeof(format) - 1) return false;
        format[size++] = ch;
        return true;
    }

    template <typename T>
    bool emit(Output& output, T value) const {
        const auto capacity = output.remaining();
        char* destination = capacity ? output.data + output.length : nullptr;
        int count;
        if (width_arg && precision_arg)
            count = std::snprintf(destination, capacity, format, width, precision, value);
        else if (width_arg || precision_arg)
            count = std::snprintf(destination, capacity, format, width_arg ? width : precision, value);
        else
            count = std::snprintf(destination, capacity, format, value);
        if (count < 0 || static_cast<size_t>(count) > INT_MAX - output.length) return false;
        output.length += count;
        return true;
    }
};

bool is_digit(char ch) { return ch >= '0' && ch <= '9'; }

enum class Length { none, narrow, wide, extended };

bool conversion(Output& output, const char*& cursor, GuestArguments& args, int saved_errno) {
    Spec spec;
    spec.add('%');
    while (*cursor && std::strchr("-+ #0", *cursor))
        if (!spec.add(*cursor++)) return false;
    if (*cursor == '*') {
        spec.width_arg = true;
        spec.width = args.next<int>();
        if (!spec.add(*cursor++)) return false;
    } else {
        while (is_digit(*cursor)) if (!spec.add(*cursor++)) return false;
    }
    if (*cursor == '.') {
        if (!spec.add(*cursor++)) return false;
        if (*cursor == '*') {
            spec.precision_arg = true;
            spec.precision = args.next<int>();
            if (!spec.add(*cursor++)) return false;
        } else {
            while (is_digit(*cursor)) if (!spec.add(*cursor++)) return false;
        }
    }
    Length length = Length::none;
    if (*cursor == 'h') {
        length = Length::narrow;
        if (!spec.add(*cursor++)) return false;
        if (*cursor == 'h' && !spec.add(*cursor++)) return false;
    } else if (*cursor && std::strchr("ljztL", *cursor)) {
        const char modifier = *cursor++;
        length = modifier == 'L' ? Length::extended : Length::wide;
        if (modifier == 'l' && *cursor == 'l') ++cursor;
    }
    if (!*cursor) return false;
    const char type = *cursor++;
    if (std::strchr("diouxX", type)) {
        if (length == Length::extended) return false;
        const bool signed_value = type == 'd' || type == 'i';
        if (length == Length::wide) {
            if (!spec.add('l') || !spec.add('l') || !spec.add(type)) return false;
            return signed_value ? spec.emit(output, args.next<long long>())
                                : spec.emit(output, args.next<unsigned long long>());
        }
        if (!spec.add(type)) return false;
        return signed_value ? spec.emit(output, args.next<int>())
                            : spec.emit(output, args.next<unsigned>());
    }
    if (length != Length::none) return false;
    if (std::strchr("aAeEfFgG", type)) return spec.add(type) && spec.emit(output, args.next<double>());
    if (type == 's') {
        const auto* string = args.next<const char*>();
        return spec.add('s') && spec.emit(output, string ? string : "(null)");
    }
    if (type == 'm') return spec.add('s') && spec.emit(output, bionic_strerror(saved_errno));
    if (type == 'c') return spec.add('c') && spec.emit(output, args.next<int>());
    if (type == 'p') return spec.add('p') && spec.emit(output, args.next<void*>());
    return false;
}

int format(char* data, size_t capacity, const char* text, GuestArguments args) {
    Output output{data, capacity};
    const int saved_errno = errno;
    bool valid = true;
    while (*text && valid) {
        const char ch = *text++;
        if (ch != '%') valid = output.literal(ch);
        else if (*text == '%') {
            ++text;
            valid = output.literal('%');
        } else {
            valid = conversion(output, text, args, saved_errno);
        }
    }
    if (capacity) data[(std::min)(output.length, capacity - 1)] = '\0';
    if (valid) return static_cast<int>(output.length);
    errno = output.length == INT_MAX ? 75 : 22;
    return -1;
}

int allocate_format(char** result, const char* text, const GuestArguments& args) {
    *result = nullptr;
    const int length = format(nullptr, 0, text, args);
    if (length < 0) return -1;
    const size_t size = static_cast<size_t>(length) + 1;
    auto* data = static_cast<char*>(bionic_malloc(size));
    if (!data) return -1;
    const int written = format(data, size, text, args);
    if (written < 0 || static_cast<size_t>(written) >= size) {
        bionic_free(data);
        return -1;
    }
    *result = data;
    return written;
}

} // namespace

extern "C" {

BIONIC_API int bionic_vsnprintf(char* out, size_t size, const char* text, const GuestArguments* args) {
    return format(out, size, text, *args);
}

BIONIC_API int __vsnprintf_chk(char* out, size_t size, int, size_t capacity,
                               const char* text, const GuestArguments* args) {
    if (size > capacity) {
        std::fputs("FORTIFY: vsnprintf destination overflow\n", stderr);
        std::abort();
    }
    return format(out, size, text, *args);
}

BIONIC_API int bionic_vasprintf(char** out, const char* text, const GuestArguments* args) {
    return allocate_format(out, text, *args);
}

BIONIC_API int bionic_vfprintf(bionic_stream* stream, const char* text, const GuestArguments* args) {
    char* data;
    const int length = allocate_format(&data, text, *args);
    if (length < 0) return length;
    const auto size = static_cast<size_t>(length);
    const auto written = bionic_fwrite(data, 1, size, stream);
    bionic_free(data);
    return written == size ? length : -1;
}

void openlog(const char* ident, int options, int facility) {
    std::lock_guard lock(log_mutex);
    std::snprintf(log_ident, sizeof(log_ident), "%s", ident ? ident : "");
    log_options = options;
    log_facility = facility;
}

void closelog() {
    std::lock_guard lock(log_mutex);
    log_ident[0] = '\0';
    log_options = 0;
    log_facility = LOG_USER;
}

int setlogmask(int mask) {
    std::lock_guard lock(log_mutex);
    const int previous = log_mask;
    if (mask) log_mask = mask;
    return previous;
}

BIONIC_API void vsyslog(int priority, const char* text, const GuestArguments* args) {
    const int saved_errno = errno;
    std::lock_guard lock(log_mutex);
    if (!(log_mask & LOG_MASK(priority & 7))) return;
    if (!(priority & ~7)) priority |= log_facility;
    const char* ident = log_ident[0] ? log_ident : getprogname();
    char prefix[256];
    if (log_options & LOG_PID)
        std::snprintf(prefix, sizeof(prefix), "<%d>%s[%lu]: ", priority, ident, GetCurrentProcessId());
    else
        std::snprintf(prefix, sizeof(prefix), "<%d>%s: ", priority, ident);
    char message[2048];
    const size_t offset = strlcpy(message, prefix, sizeof(message));
    if (format(message + offset, sizeof(message) - offset - 1, text, *args) >= 0) {
        strlcat(message, "\n", sizeof(message));
        OutputDebugStringA(message);
        if (log_options & LOG_PERROR) std::fputs(message, stderr);
    }
    errno = saved_errno;
}

}
