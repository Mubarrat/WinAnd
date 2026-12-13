#include "libc/getopt.h"

#include <cstring>
#include <string>

extern "C" {
char* bionic_optarg = nullptr;
int bionic_optind = 1;
int bionic_opterr = 1;
int bionic_optopt = 63; // '?'
int bionic_optreset = 0;
}

namespace {
struct Scanner {
    int index = 1;
    const char* nextchar = nullptr;
};
thread_local Scanner scanner;

const char* find_option(const char* spec, int ch) {
    for (const char* cursor = spec; *cursor; ++cursor) {
        if (*cursor == static_cast<char>(ch)) return cursor;
    }
    return nullptr;
}
} // namespace

int bionic_getopt_long(int argc, char* const* argv, const char* options,
                       const bionic_option* long_options, int* long_index) {
    if (bionic_optreset || scanner.index == 1) {
        scanner = Scanner{};
        bionic_optind = 1;
        bionic_optreset = 0;
    }
    if (!options || !argv) return -1;
    bionic_optarg = nullptr;
    // Permute: skip non-options (simple: stop at first non-option element).
    if (!scanner.nextchar) {
        if (scanner.index >= argc) return -1;
        const char* element = argv[scanner.index];
        if (!element || element[0] != '-' || element[1] == '\0' || std::strcmp(element, "--") == 0) {
            if (element && std::strcmp(element, "--") == 0) ++scanner.index;
            bionic_optind = scanner.index;
            return -1;
        }
        if (element[1] == '-' && element[2] != '\0') {
            // Long option.
            const char* name = element + 2;
            const char* equals = std::strchr(name, '=');
            const size_t name_length = equals ? static_cast<size_t>(equals - name) : std::strlen(name);
            const bionic_option* match = nullptr;
            int matches = 0;
            for (const bionic_option* option = long_options; option && option->name; ++option) {
                if (std::strncmp(option->name, name, name_length) == 0 &&
                    std::strlen(option->name) == name_length) {
                    match = option;
                    ++matches;
                    break;
                }
            }
            if (!match) {
                // Try unique prefix.
                for (const bionic_option* option = long_options; option && option->name; ++option) {
                    if (std::strncmp(option->name, name, name_length) == 0) { match = option; ++matches; }
                }
            }
            ++scanner.index;
            bionic_optind = scanner.index;
            if (!match || matches > 1) {
                bionic_optopt = 0;
                return '?';
            }
            if (long_index && long_options) *long_index = static_cast<int>(match - long_options);
            if (match->has_arg == required_argument) {
                if (equals) bionic_optarg = const_cast<char*>(equals + 1);
                else if (scanner.index < argc) bionic_optarg = argv[scanner.index++];
                else { bionic_optopt = match->val; return '?'; }
                bionic_optind = scanner.index;
            } else if (match->has_arg == optional_argument && equals) {
                bionic_optarg = const_cast<char*>(equals + 1);
            }
            if (match->flag) {
                *match->flag = match->val;
                return 0;
            }
            return match->val;
        }
        scanner.nextchar = element + 1;
    }
    const int ch = static_cast<unsigned char>(*scanner.nextchar);
    const char* cursor = find_option(options, ch);
    if (!cursor) {
        ++scanner.nextchar;
        if (!*scanner.nextchar) { scanner.nextchar = nullptr; ++scanner.index; bionic_optind = scanner.index; }
        bionic_optopt = ch;
        return '?';
    }
    char after = cursor[1];
    if (after == ':') {
        if (cursor[2] == ':') {
            // Optional argument attached only.
            if (scanner.nextchar[1] != '\0') bionic_optarg = const_cast<char*>(scanner.nextchar + 1);
            scanner.nextchar = nullptr;
            ++scanner.index;
        } else {
            if (scanner.nextchar[1] != '\0') {
                bionic_optarg = const_cast<char*>(scanner.nextchar + 1);
                scanner.nextchar = nullptr;
                ++scanner.index;
            } else if (scanner.index + 1 < argc) {
                bionic_optarg = argv[++scanner.index];
                scanner.nextchar = nullptr;
                ++scanner.index;
            } else {
                scanner.nextchar = nullptr;
                ++scanner.index;
                bionic_optopt = ch;
                bionic_optind = scanner.index;
                return '?';
            }
        }
    } else {
        ++scanner.nextchar;
        if (!*scanner.nextchar) { scanner.nextchar = nullptr; ++scanner.index; }
    }
    bionic_optind = scanner.index;
    return ch;
}

int bionic_getopt_long_only(int argc, char* const* argv, const char* options,
                            const bionic_option* long_options, int* long_index) {
    // Single-dash long option: rewrite a local copy of the argv array.
    if (argc > 1 && argv && argv[1] && argv[1][0] == '-' && argv[1][1] != '-' && argv[1][1] != '\0') {
        static thread_local std::string converted;
        static thread_local char* local_argv[2] = {nullptr, nullptr};
        converted = "-";
        converted += argv[1];
        local_argv[0] = argv[0];
        local_argv[1] = converted.data();
        return bionic_getopt_long(argc, local_argv, options, long_options, long_index);
    }
    return bionic_getopt_long(argc, argv, options, long_options, long_index);
}

int bionic_getsubopt(char** optionp, const char* const* tokens, char** valuep) {
    if (!optionp || !*optionp || !tokens) return -1;
    char* cursor = *optionp;
    while (*cursor == ' ' || *cursor == '\t') ++cursor;
    if (!*cursor) { *optionp = cursor; return -1; }
    char* start = cursor;
    while (*cursor && *cursor != ',' && *cursor != '=') ++cursor;
    const std::string token(start, static_cast<size_t>(cursor - start));
    for (int i = 0; tokens[i]; ++i) {
        if (token == tokens[i]) {
            if (valuep) *valuep = nullptr;
            if (*cursor == '=') {
                ++cursor;
                char* value_start = cursor;
                while (*cursor && *cursor != ',') ++cursor;
                if (valuep) *valuep = value_start;
            }
            if (*cursor == ',') ++cursor;
            *optionp = cursor;
            return i;
        }
    }
    if (valuep) *valuep = start;
    return -1;
}
