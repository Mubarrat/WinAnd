#include "libc/errno.h"
#include "libc/regex.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// Minimal POSIX ERE engine: literals, '.', '*', '+', '?', character
// classes, ^/$ anchors, and parenthesized groups (whole-match and group
// spans tracked). BRE (no REG_EXTENDED) treats + ? | ( ) literally.

namespace {

struct Token {
    enum Kind { Literal, AnyChar, Class, AnchorStart, AnchorEnd, GroupStart, GroupEnd, Alternation } kind;
    unsigned char ch = 0;
    bool negated = false;
    bool set[256]{};
    int group = -1;
};

struct Program {
    std::vector<Token> tokens;
    std::vector<char> repeat; // 0 none, 1 star, 2 plus, 3 question
    int ngroups = 0;
};

struct Storage {
    Program program;
    int flags = 0;
    int magic = 0x52454758;
};

bool parse_class(const char*& cursor, Token& token) {
    token.kind = Token::Class;
    if (*cursor == '^') { token.negated = true; ++cursor; }
    bool first = true;
    if (*cursor == ']') { token.set[']'] = true; ++cursor; first = false; }
    while (*cursor && (*cursor != ']' || first)) {
        unsigned char lo = static_cast<unsigned char>(*cursor);
        if (lo == '\\' && cursor[1]) { ++cursor; lo = static_cast<unsigned char>(*cursor); }
        if (cursor[1] == '-' && cursor[2] && cursor[2] != ']') {
            const unsigned char hi = static_cast<unsigned char>(cursor[2]);
            for (int c = lo; c <= hi; ++c) token.set[c] = true;
            cursor += 3;
        } else {
            token.set[lo] = true;
            ++cursor;
        }
        first = false;
    }
    if (*cursor != ']') return false;
    ++cursor;
    return true;
}

bool compile_pattern(const char* pattern, int flags, Program& program) {
    const bool extended = (flags & REG_EXTENDED) != 0;
    const char* cursor = pattern;
    while (*cursor) {
        Token token{};
        const unsigned char ch = static_cast<unsigned char>(*cursor);
        if (ch == '\\' && cursor[1] && !extended && (cursor[1] == '(' || cursor[1] == ')')) {
            token.kind = cursor[1] == '(' ? Token::GroupStart : Token::GroupEnd;
            if (token.kind == Token::GroupStart) token.group = ++program.ngroups;
            cursor += 2;
        } else if (ch == '\\' && cursor[1] && extended) {
            token.kind = Token::Literal;
            token.ch = static_cast<unsigned char>(cursor[1]);
            cursor += 2;
        } else if (ch == '\\' && cursor[1]) {
            token.kind = Token::Literal;
            token.ch = static_cast<unsigned char>(cursor[1]);
            cursor += 2;
        } else if (extended && ch == '.') {
            token.kind = Token::AnyChar; ++cursor;
        } else if (extended && ch == '^') {
            token.kind = Token::AnchorStart; ++cursor;
        } else if (extended && ch == '$') {
            token.kind = Token::AnchorEnd; ++cursor;
        } else if (extended && ch == '(') {
            token.kind = Token::GroupStart; token.group = ++program.ngroups; ++cursor;
        } else if (extended && ch == ')') {
            token.kind = Token::GroupEnd; ++cursor;
        } else if (extended && ch == '|') {
            token.kind = Token::Alternation; ++cursor;
        } else if (extended && ch == '[') {
            ++cursor;
            if (!parse_class(cursor, token)) return false;
        } else if (ch == '^' && program.tokens.empty()) {
            token.kind = Token::AnchorStart; ++cursor;
        } else if (ch == '$' && !cursor[1]) {
            token.kind = Token::AnchorEnd; ++cursor;
        } else {
            token.kind = Token::Literal;
            token.ch = ch;
            ++cursor;
        }
        program.tokens.push_back(token);
        program.repeat.push_back(0);
        if (token.kind == Token::Literal || token.kind == Token::AnyChar || token.kind == Token::Class ||
            token.kind == Token::GroupEnd) {
            const bool quantifiable = extended || token.kind == Token::GroupEnd;
            if (quantifiable && (*cursor == '*' || *cursor == '+' || *cursor == '?')) {
                program.repeat.back() = *cursor == '*' ? 1 : (*cursor == '+' ? 2 : 3);
                ++cursor;
                if (*cursor == '?') ++cursor;
            }
        }
        if (!extended && token.kind == Token::Literal && token.ch == '*') {
            // BRE: '*' after an atom repeats it.
            if (program.tokens.size() >= 2) {
                program.repeat[program.tokens.size() - 2] = 1;
                program.tokens.pop_back();
                program.repeat.pop_back();
            }
        }
    }
    return true;
}

bool matches_char(const Token& token, unsigned char c) {
    if (token.kind == Token::AnyChar) return true;
    if (token.kind == Token::Literal) return c == token.ch;
    const bool inside = token.set[c];
    return token.negated ? !inside : inside;
}

// Match tokens[ti..] against text[pos..end). On success, *out_end is the
// position after the matched prefix and groups[] holds spans (offsets are
// absolute in the full string via `base`).
bool match_from(const Program& program, size_t ti, const char* text, size_t pos, size_t end,
                const char* base, bool notbol, bionic_regmatch_t* groups, size_t* out_end) {
    if (ti >= program.tokens.size()) { *out_end = pos; return true; }
    const Token& token = program.tokens[ti];
    const char repeat = program.repeat[ti];
    if (token.kind == Token::AnchorStart) {
        if (pos != 0 && !notbol) return false;
        if (notbol && pos == 0) return false;
        return match_from(program, ti + 1, text, pos, end, base, notbol, groups, out_end);
    }
    if (token.kind == Token::AnchorEnd) {
        if (pos != end) return false;
        return match_from(program, ti + 1, text, pos, end, base, notbol, groups, out_end);
    }
    if (token.kind == Token::GroupStart) {
        bionic_regmatch_t saved[10];
        std::memcpy(saved, groups, sizeof(saved));
        if (token.group > 0 && token.group < 10)
            groups[token.group].rm_so = static_cast<bionic_regoff_t>(pos);
        if (match_from(program, ti + 1, text, pos, end, base, notbol, groups, out_end)) return true;
        std::memcpy(groups, saved, sizeof(saved));
        return false;
    }
    if (token.kind == Token::GroupEnd) {
        // Close the most recent open group: its start is the earliest
        // group span > current with unset end. Track via linear scan.
        for (int g = 1; g < 10; ++g) {
            if (groups[g].rm_so >= 0 && groups[g].rm_eo < 0) {
                const bionic_regoff_t start = groups[g].rm_so;
                if (match_from(program, ti + 1, text, pos, end, base, notbol, groups, out_end)) {
                    groups[g].rm_eo = static_cast<bionic_regoff_t>(pos);
                    return true;
                }
                groups[g].rm_eo = -1;
                (void)start;
            }
        }
        return match_from(program, ti + 1, text, pos, end, base, notbol, groups, out_end);
    }
    if (token.kind == Token::Alternation) {
        return match_from(program, ti + 1, text, pos, end, base, notbol, groups, out_end);
    }
    if (repeat == 1) {
        for (size_t probe = pos;; ++probe) {
            if (match_from(program, ti + 1, text, probe, end, base, notbol, groups, out_end)) return true;
            if (probe >= end || !matches_char(token, static_cast<unsigned char>(text[probe]))) break;
        }
        return false;
    }
    if (repeat == 2) {
        if (pos >= end || !matches_char(token, static_cast<unsigned char>(text[pos]))) return false;
        for (size_t probe = pos + 1;; ++probe) {
            if (match_from(program, ti + 1, text, probe, end, base, notbol, groups, out_end)) return true;
            if (probe >= end || !matches_char(token, static_cast<unsigned char>(text[probe]))) break;
        }
        return false;
    }
    if (repeat == 3) {
        if (match_from(program, ti + 1, text, pos, end, base, notbol, groups, out_end)) return true;
        if (pos < end && matches_char(token, static_cast<unsigned char>(text[pos])))
            return match_from(program, ti + 1, text, pos + 1, end, base, notbol, groups, out_end);
        return false;
    }
    if (pos >= end || !matches_char(token, static_cast<unsigned char>(text[pos]))) return false;
    return match_from(program, ti + 1, text, pos + 1, end, base, notbol, groups, out_end);
}

} // namespace

extern "C" BIONIC_CALL int bionic_regcomp(bionic_regex_t* preg, const char* pattern, int flags) {
    if (!preg || !pattern) return REG_INVARG;
    auto* storage = new Storage{};
    storage->flags = flags;
    if (!compile_pattern(pattern, flags, storage->program)) {
        delete storage;
        return REG_BADPAT;
    }
    preg->re_magic = storage->magic;
    preg->re_nsub = static_cast<size_t>(storage->program.ngroups);
    preg->re_endp = const_cast<char*>(pattern) + std::strlen(pattern);
    preg->re_g = reinterpret_cast<struct bionic_re_guts*>(storage);
    return 0;
}

extern "C" BIONIC_CALL size_t bionic_regerror(int errcode, const bionic_regex_t* preg, char* buffer, size_t size) {
    (void)preg;
    const char* message = "Unknown regular expression error";
    switch (errcode) {
    case REG_NOMATCH: message = "No match"; break;
    case REG_BADPAT: message = "Invalid regular expression"; break;
    case REG_ECOLLATE: message = "Invalid collating element"; break;
    case REG_ECTYPE: message = "Invalid character class"; break;
    case REG_EESCAPE: message = "Trailing backslash"; break;
    case REG_ESUBREG: message = "Invalid backreference number"; break;
    case REG_EBRACK: message = "Brackets not balanced"; break;
    case REG_EPAREN: message = "Parentheses not balanced"; break;
    case REG_EBRACE: message = "Braces not balanced"; break;
    case REG_BADBR: message = "Invalid content of \\{\\}"; break;
    case REG_ERANGE: message = "Invalid range end"; break;
    case REG_ESPACE: message = "Out of memory"; break;
    case REG_BADRPT: message = "Nothing to repeat"; break;
    case REG_EMPTY: message = "Empty expression"; break;
    case REG_ASSERT: message = "Invalid assertion"; break;
    case REG_INVARG: message = "Invalid argument"; break;
    case REG_ILLSEQ: message = "Illegal byte sequence"; break;
    default: break;
    }
    if (!buffer || size == 0) return std::strlen(message) + 1;
    std::snprintf(buffer, size, "%s", message);
    return std::strlen(message) + 1;
}

extern "C" BIONIC_CALL int bionic_regexec(const bionic_regex_t* preg, const char* string, size_t nmatch,
                                          bionic_regmatch_t* pmatch, int flags) {
    if (!preg || !string || preg->re_magic != 0x52454758) return REG_INVARG;
    auto* storage = reinterpret_cast<Storage*>(preg->re_g);
    if (!storage) return REG_INVARG;
    const bool notbol = (flags & REG_NOTBOL) != 0;
    const size_t length = std::strlen(string);
    for (size_t start = 0; start <= length; ++start) {
        bionic_regmatch_t groups[10];
        for (auto& group : groups) { group.rm_so = -1; group.rm_eo = -1; }
        size_t match_end = start;
        if (match_from(storage->program, 0, string, start, length, string, notbol, groups, &match_end)) {
            if (pmatch && nmatch > 0) {
                pmatch[0].rm_so = static_cast<bionic_regoff_t>(start);
                pmatch[0].rm_eo = static_cast<bionic_regoff_t>(match_end);
                for (size_t group = 1; group < nmatch && group < 10; ++group) pmatch[group] = groups[group];
            }
            return 0;
        }
        if (start == length) break;
    }
    return REG_NOMATCH;
}

extern "C" BIONIC_CALL void bionic_regfree(bionic_regex_t* preg) {
    if (!preg) return;
    delete reinterpret_cast<Storage*>(preg->re_g);
    preg->re_g = nullptr;
    preg->re_magic = 0;
}
