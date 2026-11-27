#include "libc/string.h"
#include "libc/malloc.h"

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

} // namespace

void run_string_tests() {
    strlcpy_reports_source_length_when_truncated();
    strlcat_respects_capacity_and_reports_attempted_length();
    strlcat_leaves_unterminated_destination_intact();
    memmem_finds_binary_data_and_handles_empty_needles();
    stpncpy_returns_padding_start_and_pads_destination();
    strsep_preserves_empty_fields();
    guest_allocator_exports_preserve_data_and_handle_overflow();
    strndup_returns_a_guest_freeable_terminated_prefix();
}
