#include "libc/ctype.h"

#include <array>

namespace {

constexpr bool within(int ch, int first, int last) {
    return ch >= first && ch <= last;
}

constexpr bool upper(int ch) { return within(ch, 'A', 'Z'); }
constexpr bool lower(int ch) { return within(ch, 'a', 'z'); }
constexpr bool alpha(int ch) { return upper(ch) || lower(ch); }
constexpr bool digit(int ch) { return within(ch, '0', '9'); }
constexpr bool space(int ch) { return ch == ' ' || within(ch, '\t', '\r'); }
constexpr bool control(int ch) { return within(ch, 0, 31) || ch == 127; }
constexpr bool punctuation(int ch) { return within(ch, '!', '~') && !alpha(ch) && !digit(ch); }
constexpr bool hex_letter(int ch) { return within(ch, 'A', 'F') || within(ch, 'a', 'f'); }

constexpr auto table = [] {
    std::array<char, 257> result{};
    for (int ch = 0; ch < 128; ++ch) {
        result[ch + 1] = static_cast<char>(
            (upper(ch) ? 0x01 : 0) | (lower(ch) ? 0x02 : 0) |
            (digit(ch) ? 0x04 : 0) | (space(ch) ? 0x08 : 0) |
            (punctuation(ch) ? 0x10 : 0) | (control(ch) ? 0x20 : 0) |
            (hex_letter(ch) ? 0x40 : 0) | (ch == ' ' ? 0x80 : 0));
    }
    return result;
}();

} // namespace

extern "C" {
const char* bionic_ctype_table = table.data();
}

int bionic_isalnum(int ch) { return alpha(ch) || digit(ch); }
int bionic_isalpha(int ch) { return alpha(ch); }
int bionic_isblank(int ch) { return ch == ' ' || ch == '\t'; }
int bionic_iscntrl(int ch) { return control(ch); }
int bionic_isdigit(int ch) { return digit(ch); }
int bionic_isgraph(int ch) { return within(ch, '!', '~'); }
int bionic_islower(int ch) { return lower(ch); }
int bionic_isprint(int ch) { return within(ch, ' ', '~'); }
int bionic_ispunct(int ch) { return punctuation(ch); }
int bionic_isspace(int ch) { return space(ch); }
int bionic_isupper(int ch) { return upper(ch); }
int bionic_isxdigit(int ch) { return digit(ch) || hex_letter(ch); }
int bionic_tolower(int ch) { return upper(ch) ? ch + ('a' - 'A') : ch; }
int bionic_toupper(int ch) { return lower(ch) ? ch - ('a' - 'A') : ch; }
int bionic_isascii(int ch) { return within(ch, 0, 127); }
int bionic_toascii(int ch) { return ch & 0x7f; }
int bionic__tolower(int ch) { return ch | 0x20; }
int bionic__toupper(int ch) { return ch ^ 0x20; }

int bionic_isalnum_l(int ch, void*) { return bionic_isalnum(ch); }
int bionic_isalpha_l(int ch, void*) { return bionic_isalpha(ch); }
int bionic_isblank_l(int ch, void*) { return bionic_isblank(ch); }
int bionic_iscntrl_l(int ch, void*) { return bionic_iscntrl(ch); }
int bionic_isdigit_l(int ch, void*) { return bionic_isdigit(ch); }
int bionic_isgraph_l(int ch, void*) { return bionic_isgraph(ch); }
int bionic_islower_l(int ch, void*) { return bionic_islower(ch); }
int bionic_isprint_l(int ch, void*) { return bionic_isprint(ch); }
int bionic_ispunct_l(int ch, void*) { return bionic_ispunct(ch); }
int bionic_isspace_l(int ch, void*) { return bionic_isspace(ch); }
int bionic_isupper_l(int ch, void*) { return bionic_isupper(ch); }
int bionic_isxdigit_l(int ch, void*) { return bionic_isxdigit(ch); }
int bionic_tolower_l(int ch, void*) { return bionic_tolower(ch); }
int bionic_toupper_l(int ch, void*) { return bionic_toupper(ch); }
