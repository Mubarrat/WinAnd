#include "libc/string.h"
#include "libc/malloc.h"
#include "libc/stdlib.h"

#include <Windows.h>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <string_view>
#include "libc/errno.h"

namespace {

void require(bool success, std::source_location location = std::source_location::current()) {
    if (success) return;
    std::fprintf(stderr, "%s:%u: check failed\n", location.file_name(), location.line());
    std::abort();
}

void strlcpy_reports_source_length_when_truncated() {
    // Arrange
    char destination[4] = {};

    // Act
    const size_t length = strlcpy(destination, "abcdef", sizeof(destination));

    // Assert
    require(length == 6);
    require(std::string_view(destination) == "abc");
}

void strlcat_respects_capacity_and_reports_attempted_length() {
    // Arrange
    char destination[5] = "ab";

    // Act
    const size_t length = strlcat(destination, "cdef", sizeof(destination));

    // Assert
    require(length == 6);
    require(std::string_view(destination) == "abcd");
}

void strlcat_leaves_unterminated_destination_intact() {
    // Arrange
    char destination[] = {'a', 'b'};

    // Act
    const size_t length = strlcat(destination, "xyz", sizeof(destination));

    // Assert
    require(length == 5);
    require(std::string_view(destination, sizeof(destination)) == "ab");
}

void memmem_finds_binary_data_and_handles_empty_needles() {
    // Arrange
    const unsigned char haystack[] = {0, 255, 0, 254, 1};
    const unsigned char needle[] = {0, 254};

    // Act
    const void* found = memmem(haystack, sizeof(haystack), needle, sizeof(needle));
    const void* empty = memmem(haystack, 0, needle, 0);
    const void* missing = memmem(haystack, 1, needle, sizeof(needle));

    // Assert
    require(found == haystack + 2);
    require(empty == haystack);
    require(missing == nullptr);
}

void stpncpy_returns_padding_start_and_pads_destination() {
    // Arrange
    char destination[] = "12345";

    // Act
    const char* end = stpncpy(destination, "ab", 4);

    // Assert
    require(end == destination + 2);
    require(std::string_view(destination, 5) == std::string_view("ab\0\0" "5", 5));
}

void strsep_preserves_empty_fields() {
    // Arrange
    char input[] = "x::";
    char* cursor = input;

    // Act
    const char* first = strsep(&cursor, ":");
    const char* second = strsep(&cursor, ":");
    const char* third = strsep(&cursor, ":");
    const char* exhausted = strsep(&cursor, ":");

    // Assert
    require(first == input && std::string_view(first) == "x");
    require(second == input + 2 && *second == '\0');
    require(third == input + 3 && *third == '\0');
    require(exhausted == nullptr && cursor == nullptr);
}

void guest_allocator_exports_preserve_data_and_handle_overflow() {
    // Arrange
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    require(module != nullptr);
    const auto allocate = std::bit_cast<decltype(&bionic_calloc)>(GetProcAddress(module, "calloc"));
    const auto resize = std::bit_cast<decltype(&bionic_realloc)>(GetProcAddress(module, "realloc"));
    const auto release = std::bit_cast<decltype(&bionic_free)>(GetProcAddress(module, "free"));
    require(allocate && resize && release);

    // Act
    auto* bytes = static_cast<unsigned char*>(allocate(4, 1));
    require(bytes != nullptr);
    const bool zeroed = bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 0;
    bytes[2] = 42;
    auto* expanded = static_cast<unsigned char*>(resize(bytes, 8));
    require(expanded != nullptr);
    const auto overflow = reallocarray(expanded, SIZE_MAX, 2);
    const int error = errno;

    // Assert
    require(zeroed && expanded[2] == 42 && malloc_usable_size(expanded) >= 8);
    require(overflow == nullptr && error == 12);
    release(expanded);
}

void strndup_returns_a_guest_freeable_terminated_prefix() {
    // Arrange
    const char source[] = {'a', 'b', 'c'};

    // Act
    auto* copy = strndup(source, sizeof(source));

    // Assert
    require(copy && std::string_view(copy) == "abc");
    bionic_free(copy);
}

void guest_memory_exports_use_the_system_v_calling_convention() {
    // Arrange
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    require(module != nullptr);
    using Copy = void* (BIONIC_CALL *)(void*, const void*, size_t);
    using Fill = void* (BIONIC_CALL *)(void*, int, size_t);
    using Length = size_t (BIONIC_CALL *)(const char*);
    const auto copy = std::bit_cast<Copy>(GetProcAddress(module, "memcpy"));
    const auto move = std::bit_cast<Copy>(GetProcAddress(module, "memmove"));
    const auto fill = std::bit_cast<Fill>(GetProcAddress(module, "memset"));
    const auto length = std::bit_cast<Length>(GetProcAddress(module, "strlen"));
    require(copy && move && fill && length);
    char buffer[8]{};

    // Act
    const auto copied = copy(buffer, "abc", 3);
    const auto moved = move(buffer + 1, buffer, 3);
    const auto filled = fill(buffer, 'x', 1);

    // Assert
    require(copied == buffer && moved == buffer + 1 && filled == buffer);
    require(length(buffer) == 4 && std::string_view(buffer) == "xabc");
}

void fortified_copy_and_length_accept_buffers_at_their_boundary() {
    // Arrange
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    require(module != nullptr);
    using Copy = void* (BIONIC_CALL *)(void*, const void*, size_t, size_t);
    using Length = size_t (BIONIC_CALL *)(const char*, size_t);
    const auto copy = std::bit_cast<Copy>(GetProcAddress(module, "__memcpy_chk"));
    const auto length = std::bit_cast<Length>(GetProcAddress(module, "__strlen_chk"));
    require(copy && length);
    char text[4];

    // Act
    const auto copied = copy(text, "abc", sizeof(text), sizeof(text));
    const auto characters = length(text, sizeof(text));

    // Assert
    require(copied == text && characters == 3 && std::string_view(text) == "abc");
}

using Finalize = void (BIONIC_CALL *)(void*);

struct Destruction {
    int* trace;
    int digit;
    Finalize finalize;
    void* dso;
};

void BIONIC_CALL record_destruction(void* argument) {
    const auto& item = *static_cast<Destruction*>(argument);
    *item.trace = *item.trace * 10 + item.digit;
    if (item.finalize) item.finalize(item.dso);
}

void guest_destructors_finalize_in_reverse_order_once_per_dso() {
    // Arrange
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    require(module != nullptr);
    using Register = int (BIONIC_CALL *)(void (BIONIC_CALL *)(void*), void*, void*);
    const auto add = std::bit_cast<Register>(GetProcAddress(module, "__cxa_atexit"));
    const auto finalize = std::bit_cast<Finalize>(GetProcAddress(module, "__cxa_finalize"));
    require(add && finalize);
    int trace = 0;
    int first_dso = 0;
    int second_dso = 0;
    Destruction first{&trace, 1, nullptr, nullptr};
    Destruction second{&trace, 2, finalize, &first_dso};
    Destruction other{&trace, 3, nullptr, nullptr};
    require(add(record_destruction, &first, &first_dso) == 0);
    require(add(record_destruction, &other, &second_dso) == 0);
    require(add(record_destruction, &second, &first_dso) == 0);

    // Act
    finalize(&first_dso);
    finalize(&first_dso);
    const int before_second_dso = trace;
    finalize(&second_dso);

    // Assert
    require(before_second_dso == 21 && trace == 213);
}

void guest_error_messages_use_android_errno_values() {
    // Arrange
    char short_buffer[5]{};
    char unknown[32]{};
    errno = 77;

    // Act
    const int truncated = strerror_r(110, short_buffer, sizeof(short_buffer));
    const int formatted = strerror_r(-123, unknown, sizeof(unknown));

    // Assert
    require(std::string_view(strerrorname_np(110)) == "ETIMEDOUT");
    require(std::string_view(bionic_strerror(110)) == "Connection timed out");
    require(truncated == 34 && std::string_view(short_buffer) == "Conn");
    require(formatted == 0 && std::string_view(unknown) == "Unknown error -123" && errno == 77);
    require(strerrorname_np(-123) == nullptr);
}

void guest_integer_conversion_uses_lp64_limits_and_consumes_overflow_digits() {
    // Arrange
    char* end = nullptr;
    errno = 77;

    // Act
    const auto minimum = bionic_strtoll(" -9223372036854775808!", &end, 0);
    const bool signed_end = *end == '!' && errno == 77;
    const auto overflow = bionic_strtoull("184467440737095516160x", &end, 10);

    // Assert
    require(minimum == INT64_MIN && signed_end);
    require(overflow == UINT64_MAX && *end == 'x' && errno == 34);
    require(bionic_strtoull("0x2a!", &end, 0) == 42 && *end == '!');
    require(bionic_strtoull("-1", nullptr, 10) == UINT64_MAX);
}

void guest_search_handles_terminators_and_bounded_binary_input() {
    // Arrange
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    require(module != nullptr);
    using Search = char* (BIONIC_CALL *)(const char*, int);
    using Length = size_t (BIONIC_CALL *)(const char*, size_t);
    const auto reverse = std::bit_cast<Search>(GetProcAddress(module, "strrchr"));
    const auto length = std::bit_cast<Length>(GetProcAddress(module, "strnlen"));
    require(reverse && length);
    const char text[] = "abca";
    const unsigned char binary[] = {255, 0, 255};

    // Act
    const auto* last = reverse(text, 'a');
    const auto* end = strchrnul(text, 'x');
    const auto* byte = memrchr(binary, -1, sizeof(binary));
    const auto bounded = length(reinterpret_cast<const char*>(binary), 1);

    // Assert
    require(last == text + 3 && end == text + 4);
    require(byte == binary + 2 && bounded == 1);
}

} // namespace

void run_string_tests() {
    guest_search_handles_terminators_and_bounded_binary_input();
    guest_integer_conversion_uses_lp64_limits_and_consumes_overflow_digits();
    guest_error_messages_use_android_errno_values();
    guest_destructors_finalize_in_reverse_order_once_per_dso();
    fortified_copy_and_length_accept_buffers_at_their_boundary();
    guest_memory_exports_use_the_system_v_calling_convention();
    strlcpy_reports_source_length_when_truncated();
    strlcat_respects_capacity_and_reports_attempted_length();
    strlcat_leaves_unterminated_destination_intact();
    memmem_finds_binary_data_and_handles_empty_needles();
    stpncpy_returns_padding_start_and_pads_destination();
    strsep_preserves_empty_fields();
    guest_allocator_exports_preserve_data_and_handle_overflow();
    strndup_returns_a_guest_freeable_terminated_prefix();
}
