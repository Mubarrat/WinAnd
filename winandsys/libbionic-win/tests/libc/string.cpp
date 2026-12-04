#include <array>
#include <algorithm>
#include "libc/bionic/malloc.h"
#include "libc/unwind/exception.h"
#include "libc/string.h"
#include "libc/strings.h"
#include "libc/locale.h"
#include "libc/libgen.h"
#include "libc/sched.h"
#include "libc/syslog.h"
#include "libc/wchar.h"
#include "libc/wctype.h"
#include "libc/sys/system_properties.h"
#include "libc/android/api-level.h"
#include "libc/malloc.h"
#include "libc/stdlib.h"

#include <Windows.h>
#include <bit>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <string_view>
#include <thread>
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

void fortified_string_append_and_search_accept_exact_sizes() {
    // Arrange
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    using Append = char* (BIONIC_CALL *)(char*, const char*, size_t, size_t);
    using Search = void* (BIONIC_CALL *)(const void*, int, size_t, size_t);
    const auto append = std::bit_cast<Append>(GetProcAddress(module, "__strncat_chk"));
    const auto search = std::bit_cast<Search>(GetProcAddress(module, "__memrchr_chk"));
    require(append && search);
    char text[5] = "ab";

    // Act
    const auto* destination = append(text, "bx!", 2, sizeof(text));
    const auto* last = search(text, 'b', sizeof(text), sizeof(text));

    // Assert
    require(destination == text && std::string_view(text) == "abbx" && last == text + 2);
}

void fortified_copy_and_length_accept_buffers_at_their_boundary() {
    // Arrange
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    require(module != nullptr);
    using Copy = void* (BIONIC_CALL *)(void*, const void*, size_t, size_t);
    using Length = size_t (BIONIC_CALL *)(const char*, size_t);
    const auto copy = std::bit_cast<Copy>(GetProcAddress(module, "__memcpy_chk"));
    const auto copy_end = std::bit_cast<Copy>(GetProcAddress(module, "__mempcpy_chk"));
    const auto length = std::bit_cast<Length>(GetProcAddress(module, "__strlen_chk"));
    require(copy && copy_end && length);
    char text[4];

    // Act
    const auto copied = copy(text, "abc", sizeof(text), sizeof(text));
    const auto characters = length(text, sizeof(text));

    // Assert
    require(copied == text && characters == 3 && std::string_view(text) == "abc");
    require(copy_end(text, "xyz", sizeof(text), sizeof(text)) == text + sizeof(text));
    require(std::string_view(text) == "xyz");
    require(copy_end(text, "", 0, 0) == text);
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

void case_insensitive_search_honors_length_and_unsigned_bytes() {
    // Arrange
    const char text[] = "xxAbCy";

    // Act
    const auto* found = strcasestr(text, "aBc");
    const auto* missing = strcasestr(text, "ABCYZ");
    const int prefix = strncasecmp("AbC", "aBd", 2);
    const int high_byte = strcasecmp("\xff", "\x7f");

    // Assert
    require(found == text + 2 && missing == nullptr);
    require(prefix == 0 && high_byte > 0 && strcasestr(text, "") == text);
}

void reentrant_tokenizers_keep_independent_cursors() {
    // Arrange
    char left[] = "::one:::two:";
    char right[] = "x,y";
    char* left_cursor = nullptr;
    char* right_cursor = nullptr;

    // Act
    const char* one = strtok_r(left, ":", &left_cursor);
    const char* x = strtok_r(right, ",", &right_cursor);
    const char* two = strtok_r(nullptr, ":", &left_cursor);
    const char* y = strtok_r(nullptr, ",", &right_cursor);
    const char* exhausted = strtok_r(nullptr, ":", &left_cursor);

    // Assert
    require(one && two && x && y && exhausted == nullptr);
    require(std::string_view(one) == "one" && std::string_view(two) == "two");
    require(std::string_view(x) == "x" && std::string_view(y) == "y");
}

void copy_functions_return_guest_buffer_positions() {
    // Arrange
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    using Copy = void* (BIONIC_CALL *)(void*, const void*, int, size_t);
    const auto copy = std::bit_cast<Copy>(GetProcAddress(module, "memccpy"));
    require(copy != nullptr);
    const unsigned char source[] = {1, 255, 2};
    unsigned char destination[] = {9, 9, 9};
    char text[4] = {};

    // Act
    const auto* after_stop = copy(destination, source, -1, sizeof(source));
    const auto* terminator = stpcpy(text, "abc");

    // Assert
    require(after_stop == destination + 2 && destination[1] == 255 && destination[2] == 9);
    require(terminator == text + 3 && std::string_view(text) == "abc");
}

void guest_log_mask_reports_previous_state() {
    // Arrange
    const int original = setlogmask(0);
    openlog("winand-test", LOG_PID, LOG_USER);

    // Act
    const int before = setlogmask(LOG_MASK(3));
    const int current = setlogmask(0);
    const int restored = setlogmask(original);
    closelog();

    // Assert
    require(before == original && current == LOG_MASK(3) && restored == current);
    require(std::string_view(strsignal(11)) == "Segmentation fault");
    require(std::string_view(strsignal(42)) == "Real-time signal 0");
}

void guest_setenv_updates_environ_and_honors_overwrite() {
    const char name[] = "WINAND_LIBC_TEST_SETENV";
    require(setenv(name, "initial", 1) == 0);
    require(setenv(name, "ignored", 0) == 0);
    require(std::string_view(bionic_getenv(name)) == "initial");
    require(setenv(name, "", 1) == 0 && bionic_getenv(name) && !*bionic_getenv(name));
    require(setenv("WINAND_LIBC_TEST_setenv", "lower", 1) == 0 && !*bionic_getenv(name));
    require(std::string_view(bionic_getenv("WINAND_LIBC_TEST_setenv")) == "lower");
    require(setenv("bad=name", "x", 1) == -1 && errno == 22);
}

void guest_environment_exports_a_terminated_entry_list() {
    // Arrange
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    const auto* variable = reinterpret_cast<char***>(GetProcAddress(module, "environ"));
    const auto* expected = secure_getenv("SystemRoot");

    // Act
    bool found = false;
    if (variable && *variable && expected) {
        for (const char* const* entry = *variable; *entry; ++entry) {
            const std::string_view text(*entry);
            constexpr std::string_view name = "SystemRoot=";
            const auto equal_case_insensitive = [](unsigned char left, unsigned char right) {
                return std::tolower(left) == std::tolower(right);
            };
            if (text.size() >= name.size() &&
                std::equal(text.begin(), text.begin() + name.size(), name.begin(),
                           equal_case_insensitive) &&
                text.substr(name.size()) == expected)
                found = true;
        }
    }

    // Assert
    require(found);
}

void guest_wide_numbers_preserve_lp64_ranges_and_input_positions() {
    // Arrange
    const bionic_wchar_t integer[]{'4', '2', '9', '4', '9', '6', '7', '2', '9', '7', 0x20ac, 0};
    const bionic_wchar_t decimal[]{'1', '.', '2', '5', '!', 0};
    bionic_wchar_t* stop = nullptr;

    // Act
    const auto number = bionic_wcstol(integer, &stop, 10);
    const bool ended_at_unicode = stop == integer + 10;
    const auto fraction = bionic_wcstod(decimal, &stop);
    bionic_srand(19);
    const int random = bionic_rand();
    bionic_srand(19);
    const int repeated = bionic_rand();

    // Assert
    require(number == 4294967297LL && ended_at_unicode);
    require(fraction == 1.25 && stop == decimal + 4);
    require(random >= 0 && repeated == random);
}

void guest_wide_classification_uses_unicode_scalar_values() {
    // Arrange
    constexpr uint32_t deseret_capital = 0x10400;
    constexpr uint32_t deseret_small = 0x10428;

    // Act
    const int alphabetic = bionic_iswalpha_l(deseret_capital, nullptr);
    const auto lowered = bionic_towlower_l(deseret_capital, nullptr);
    const auto upper = bionic_towupper_l(deseret_small, nullptr);
    const int whitespace = bionic_iswspace_l(0x2003, nullptr);
    const int digit = bionic_iswdigit_l(0x0662, nullptr);

    // Assert
    require(alphabetic && lowered == deseret_small && upper == deseret_capital);
    require(whitespace && digit && !bionic_iswalpha(0xd800) && !bionic_iswprint(UINT32_MAX));
}

void guest_wide_copy_preserves_codepoints_and_returns_padding_start() {
    // Arrange
    const bionic_wchar_t input[]{0x1f600, 'x', 0};
    bionic_wchar_t output[]{9, 9, 9, 9, 9};

    // Act
    const auto* terminator = bionic_wcpncpy(output, input, 4);
    const auto* found = bionic_wcsstr(output, input + 1);
    const bool before_move = !output[2] && !output[3] && output[4] == 9;
    bionic_wmemmove(output + 1, output, 3);

    // Assert
    require(terminator == output + 2 && found == output + 1 && before_move);
    require(output[1] == 0x1f600 && output[2] == 'x' && output[3] == 0);
    require(bionic_wcscmp(output + 1, input) == 0 && bionic_wcsrchr(output + 1, 0) == output + 3);
}

void guest_wide_string_operations_use_four_byte_elements() {
    // Arrange
    const bionic_wchar_t text[] = {0x10400, 0x20ac, 0};
    const bionic_wchar_t alternate[] = {0x10400, 0x20ad, 0};
    bionic_wchar_t key[2]{};

    // Act
    const auto length = bionic_wcslen(text);
    const auto key_length = bionic_wcsxfrm_l(key, text, 2, nullptr);
    const auto* found = bionic_wmemchr(text, 0x20ac, 2);
    const auto order = bionic_wmemcmp(text, alternate, 2);

    // Assert
    require(length == 2 && key_length == 2 && key[0] == 0x10400 && !key[1]);
    require(found == text + 1 && order < 0 && bionic_wcscoll_l(text, alternate, nullptr) < 0);
}

void guest_multibyte_conversion_resumes_utf8_and_rejects_surrogates() {
    // Arrange
    static_assert(sizeof(bionic_mbstate_t) == 8 && sizeof(bionic_wchar_t) == 4);
    bionic_mbstate_t state{};
    bionic_wchar_t value = 0;
    char bytes[4]{};

    // Act
    const auto part = bionic_mbrtowc(&value, "\xf0\x9f", 2, &state);
    const int pending = bionic_mbsinit(&state);
    const auto completed = bionic_mbrtowc(&value, "\x98\x80", 2, &state);
    const auto encoded = bionic_wcrtomb(bytes, value, &state);
    const auto rejected = bionic_mbrtowc(nullptr, "\xed\xa0\x80", 3, &state);
    const int error = errno;

    // Assert
    require(part == static_cast<size_t>(-2) && !pending && completed == 2 && value == 0x1f600);
    require(encoded == 4 && std::string_view(bytes, 4) == "\xf0\x9f\x98\x80");
    require(rejected == static_cast<size_t>(-1) && error == 84 && bionic_mbsinit(&state));
}

void guest_wide_string_conversion_preserves_cursor_at_capacity() {
    // Arrange
    const bionic_wchar_t wide[] = {'A', 0x20ac, 0};
    const auto* input = wide;
    char bytes[5]{};
    bionic_wchar_t decoded[3]{};

    // Act
    const auto first = bionic_wcsnrtombs(bytes, &input, 3, 3, nullptr);
    const bool stopped = input == wide + 1;
    const auto second = bionic_wcsrtombs(bytes + first, &input, sizeof(bytes) - first, nullptr);
    const char* reverse = bytes;
    const auto count = bionic_mbsrtowcs(decoded, &reverse, 3, nullptr);

    // Assert
    require(first == 1 && stopped && second == 3 && !input);
    require(count == 2 && !reverse && decoded[0] == 'A' && decoded[1] == 0x20ac && !decoded[2]);
}

void guest_path_and_process_names_match_their_sources() {
    // Arrange
    const char path[] = "/apex/runtime//bin/art///";

    // Act
    const auto* base = basename(path);
    const auto* parent = dirname(path);
    const auto* program = getprogname();
    const int yielded = sched_yield();

    // Assert
    require(base && parent && std::string_view(base) == "art");
    require(std::string_view(parent) == "/apex/runtime//bin");
    require(std::string_view(basename("///")) == "/" && std::string_view(dirname(nullptr)) == ".");
    require(program && std::string_view(program) == "libbionic-win_tests.exe" && yielded == 0);
}

void guest_program_name_uses_final_path_component() {
    const auto* original = getprogname();
    static const char path[] = "/system/bin/app_process64";

    setprogname(path);
    const auto* name = getprogname();
    setprogname(original);

    require(name == path + sizeof("/system/bin/") - 1);
    require(std::string_view(name) == "app_process64");
    require(getprogname() == original);
}

void system_property_updates_preserve_handles_and_wake_waiters() {
    // Arrange
    const char name[] = "debug.winand.test.property";
    require(__system_property_set(name, "old") == 0);
    const auto* property = __system_property_find(name);
    require(property != nullptr);
    const auto old_serial = __system_property_serial(property);
    const auto old_area = __system_property_area_serial();
    require(__system_properties_zygote_reload() == -1);
    require(__system_property_area_serial() == old_area);
    const bionic_timespec timeout{1, 0};
    uint32_t serial = 0;

    // Act
    std::thread writer([&] { require(__system_property_set(name, "new") == 0); });
    const bool updated = __system_property_wait(property, old_serial, &serial, &timeout);
    writer.join();
    char value[PROP_VALUE_MAX]{};
    const int size = __system_property_get(name, value);
    const bionic_timespec immediate{};
    const bool repeated = __system_property_wait(property, serial, &serial, &immediate);

    // Assert
    require(updated && !repeated && serial != old_serial && __system_property_area_serial() != old_area);
    require(property == __system_property_find(name) && size == 3 && std::string_view(value) == "new");
}

void system_property_seed_sets_guest_api_level() {
    // Arrange
    const char name[] = "ro.build.version.sdk";

    // Act
    const int seeded = winand_property_seed(name, "37");
    const int rejected = __system_property_set(name, "38");
    const int level = android_get_device_api_level();

    // Assert
    require(seeded == 0 && rejected == -1 && level == 37);
}

void guest_locale_conversions_use_android_numeric_and_byte_order() {
    // Arrange
    const auto locale = newlocale(BIONIC_LC_ALL_MASK, "C.UTF-8", nullptr);
    require(locale != nullptr);
    char* tail = nullptr;
    char key[3]{};
    errno = 0;

    // Act
    const auto fraction = bionic_strtod_l("0x1.8p+2!", &tail, locale);
    const bool parsed_hex = fraction == 6.0 && *tail == '!';
    const auto overflow = bionic_strtof_l("1e1000?", &tail, locale);
    const int range_error = errno;
    const bool parsed_overflow = overflow > 0 && *tail == '?';
    const auto integer = bionic_strtoll_l("0x100000000", &tail, 0, locale);
    const auto key_length = bionic_strxfrm_l(key, "zeta", sizeof(key), locale);
    const int ordering = bionic_strcoll_l("Z", "a", locale);
    freelocale(locale);

    // Assert
    require(parsed_hex && parsed_overflow && range_error == 34);
    require(integer == 0x100000000LL && *tail == '\0');
    require(key_length == 4 && std::string_view(key) == "ze" && ordering < 0);
}

void guest_locale_overrides_are_thread_local() {
    // Arrange
    const auto* original = bionic_setlocale(6, nullptr);
    const auto ascii = newlocale(BIONIC_LC_ALL_MASK, "POSIX", nullptr);
    require(original && ascii && bionic_setlocale(6, "en_US.UTF-8"));
    const auto copy = duplocale(ascii);
    require(copy && copy != ascii);

    // Act
    const auto previous = uselocale(copy);
    const size_t local_width = __ctype_get_mb_cur_max();
    size_t other_width = 0;
    std::thread worker([&] { other_width = __ctype_get_mb_cur_max(); });
    worker.join();
    const auto prior = uselocale(previous);
    const auto* conventions = bionic_localeconv();
    const auto* unsupported = bionic_setlocale(6, "unknown");
    const int error = errno;
    require(bionic_setlocale(6, original));
    freelocale(copy);
    freelocale(ascii);

    // Assert
    require(previous == BIONIC_LC_GLOBAL_LOCALE && prior == copy);
    require(local_width == 1 && other_width == 4);
    require(std::string_view(conventions->decimal_point) == "." && !unsupported && error == 2);
}

void guest_allocator_options_query_capabilities_and_purge() {
    auto* memory = static_cast<unsigned char*>(bionic_malloc(64));
    require(memory != nullptr);
    memory[0] = 0x42;
    bool tagged = true;

    const bool queried = android_mallopt(M_MEMTAG_STACK_IS_ON, &tagged, sizeof(tagged));
    const int purged = mallopt(M_PURGE, 0);

    require(queried && !tagged && purged == 1 && memory[0] == 0x42);
    require(!android_mallopt(M_GET_PROCESS_PROFILEABLE, &tagged, 0) && errno == 22);
    require(mallopt(0, 0) == 0 && errno == 95);
    bionic_free(memory);
}

void binary128_scaling_handles_subnormals_without_losing_precision() {
    using Words = std::array<uint64_t, 2>;
    const auto smallest = std::bit_cast<bionic_long_double>(Words{1, 0});
    const auto one = std::bit_cast<bionic_long_double>(Words{0, 0x3fff000000000000});
    int exponent = 0;

    const auto fraction = std::bit_cast<Words>(bionic_frexpl(smallest, &exponent));
    const auto scaled = std::bit_cast<Words>(bionic_ldexpl(one, -16494));
    const auto restored = std::bit_cast<Words>(bionic_ldexpl(smallest, 16494));

    require(exponent == -16493 && fraction == Words{0, 0x3ffe000000000000});
    require(scaled == Words{1, 0} && restored == Words{0, 0x3fff000000000000});
}

void long_double_conversion_preserves_binary128_precision() {
    // Arrange
    const char input[] = "0x1.0000000000000000000000000001p0!";
    const bionic_wchar_t wide[] = {'-', '2', '!', 0};
    char* end = nullptr;
    bionic_wchar_t* wide_end = nullptr;
    struct Words { uint64_t low, high; };

    // Act
    const auto precise = std::bit_cast<Words>(bionic_strtold_l(input, &end, nullptr));
    const auto negative = std::bit_cast<Words>(bionic_wcstold(wide, &wide_end));

    // Assert
    require(precise.high == 0x3fff000000000000ULL && precise.low == 1 && *end == '!');
    require(negative.high == 0xc000000000000000ULL && negative.low == 0 && wide_end == wide + 2);
}

void heap_statistics_track_live_bytes_across_resize_and_free() {
    // Arrange
    const auto before = mallinfo();
    auto* pointer = memalign(64, 256);
    require(pointer);
    const auto initial_size = malloc_usable_size(pointer);
    const auto allocated = mallinfo2();

    // Act
    pointer = bionic_realloc(pointer, 1024);
    require(pointer);
    const auto resized_size = malloc_usable_size(pointer);
    const auto resized = mallinfo();
    bionic_free(pointer);
    const auto released = mallinfo2();

    // Assert
    require(allocated.uordblks == before.uordblks + initial_size);
    require(resized.uordblks == before.uordblks + resized_size);
    require(released.uordblks == before.uordblks);
    require(released.usmblks >= resized.uordblks);
}

int unwind_cleanup_reason;
bionic::unwind::Exception* cleaned_exception;

void BIONIC_CALL record_unwind_cleanup(bionic::unwind::Reason reason,
                                      bionic::unwind::Exception* exception) {
    unwind_cleanup_reason = static_cast<int>(reason);
    cleaned_exception = exception;
}

void deleting_guest_exception_invokes_its_itanium_cleanup_callback() {
    // Arrange
    bionic::unwind::Exception raised{0, record_unwind_cleanup, 0, 0};
    bionic::unwind::Exception empty{};

    // Act
    _Unwind_DeleteException(&empty);
    _Unwind_DeleteException(&raised);

    // Assert
    require(cleaned_exception == &raised && unwind_cleanup_reason == 1);
}

void BIONIC_CALL inspect_property_visit(const prop_info* item, void* state) {
    if (item != __system_property_find("debug.winand.foreach")) return;
    auto& seen = *static_cast<bool*>(state);
    seen = __system_property_set("debug.winand.foreach", "updated") == 0;
}

void property_enumeration_allows_reentrant_updates() {
    // Arrange
    require(__system_property_set("debug.winand.foreach", "initial") == 0);
    bool seen = false;
    char value[PROP_VALUE_MAX]{};

    // Act
    const int status = __system_property_foreach(inspect_property_visit, &seen);
    const int length = __system_property_get("debug.winand.foreach", value);

    // Assert
    require(status == 0 && seen && length == 7 && std::string_view(value) == "updated");
}

} // namespace

void run_string_tests() {
    property_enumeration_allows_reentrant_updates();
    deleting_guest_exception_invokes_its_itanium_cleanup_callback();
    long_double_conversion_preserves_binary128_precision();
    binary128_scaling_handles_subnormals_without_losing_precision();
    guest_allocator_options_query_capabilities_and_purge();
    heap_statistics_track_live_bytes_across_resize_and_free();
    guest_log_mask_reports_previous_state();
    guest_environment_exports_a_terminated_entry_list();
    guest_setenv_updates_environ_and_honors_overwrite();
    guest_wide_numbers_preserve_lp64_ranges_and_input_positions();
    guest_wide_classification_uses_unicode_scalar_values();
    guest_wide_string_operations_use_four_byte_elements();
    guest_wide_copy_preserves_codepoints_and_returns_padding_start();
    guest_multibyte_conversion_resumes_utf8_and_rejects_surrogates();
    guest_wide_string_conversion_preserves_cursor_at_capacity();
    guest_path_and_process_names_match_their_sources();
    guest_program_name_uses_final_path_component();
    system_property_updates_preserve_handles_and_wake_waiters();
    system_property_seed_sets_guest_api_level();
    guest_locale_conversions_use_android_numeric_and_byte_order();
    guest_locale_overrides_are_thread_local();
    case_insensitive_search_honors_length_and_unsigned_bytes();
    reentrant_tokenizers_keep_independent_cursors();
    copy_functions_return_guest_buffer_positions();
    guest_search_handles_terminators_and_bounded_binary_input();
    guest_integer_conversion_uses_lp64_limits_and_consumes_overflow_digits();
    guest_error_messages_use_android_errno_values();
    guest_destructors_finalize_in_reverse_order_once_per_dso();
    fortified_copy_and_length_accept_buffers_at_their_boundary();
    fortified_string_append_and_search_accept_exact_sizes();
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
