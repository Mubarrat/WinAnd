#include "libc/glob.h"
#include "libc/dirent.h"
#include "libc/fnmatch.h"
#include "libc/malloc.h"
#include "libc/sys/stat.h"
#include "libc/unistd.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "libc/errno.h"

namespace {

bool has_wildcard(const char* pattern) {
    for (const char* cursor = pattern; *cursor; ++cursor) {
        if (*cursor == '*' || *cursor == '?' || *cursor == '[') return true;
        if (*cursor == '\\' && cursor[1]) ++cursor;
    }
    return false;
}

std::string directory_part(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) return ".";
    if (slash == 0) return "/";
    return path.substr(0, slash);
}

std::string base_part(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) return path;
    return path.substr(slash + 1);
}

void collect(const std::string& pattern, const std::string& prefix,
             std::vector<std::string>& matches, int flags) {
    // Split pattern at the first '/'.
    const size_t slash = pattern.find('/');
    const std::string head = slash == std::string::npos ? pattern : pattern.substr(0, slash);
    const std::string tail = slash == std::string::npos ? std::string() : pattern.substr(slash + 1);
    const std::string directory = prefix.empty() ? directory_part(head) : prefix;
    const std::string name_pattern = prefix.empty() && slash != std::string::npos
        ? (directory == "." ? head : base_part(head))
        : head;
    DIR* dir = opendir(directory.c_str());
    if (!dir) return;
    while (auto* entry = readdir(dir)) {
        if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) continue;
        // Leading-dot rule: pattern must start with '.' to match dotfiles.
        if (entry->d_name[0] == '.' && name_pattern[0] != '.') continue;
        if (fnmatch(name_pattern.c_str(), entry->d_name, flags & GLOB_NOESCAPE ? FNM_NOESCAPE : 0) != 0)
            continue;
        std::string full = prefix;
        if (!full.empty() && full.back() != '/') full += '/';
        full += entry->d_name;
        if (tail.empty()) {
            matches.push_back(full);
        } else {
            collect(tail, full, matches, flags);
        }
    }
    closedir(dir);
}

bool is_directory(const std::string& path) {
    struct stat info{};
    if (stat(path.c_str(), &info) != 0) return false;
    return (info.st_mode & 0170000) == 0040000;
}

} // namespace

int bionic_glob(const char* pattern, int flags, int (*errfunc)(const char*, int),
                bionic_glob_t* result) {
    (void)errfunc;
    if (!pattern || !result) { errno = 22; return GLOB_NOSPACE; }
    if (!(flags & GLOB_APPEND)) {
        result->gl_pathc = 0;
        result->gl_matchc = 0;
        result->gl_flags = flags;
        result->gl_pathv = nullptr;
    }
    std::vector<std::string> matches;
    if (has_wildcard(pattern)) {
        // Handle leading '/' by treating prefix as root.
        if (pattern[0] == '/') {
            collect(std::string(pattern + 1), "/", matches, flags);
        } else {
            collect(pattern, "", matches, flags);
        }
        if (!(flags & GLOB_NOSORT)) std::sort(matches.begin(), matches.end());
    } else {
        struct stat info{};
        if (stat(pattern, &info) == 0) matches.emplace_back(pattern);
    }
    if (matches.empty()) {
        if (flags & GLOB_NOCHECK) matches.emplace_back(pattern);
        else return GLOB_NOMATCH;
    }
    const size_t existing = result->gl_pathc;
    const size_t offset = (flags & GLOB_DOOFFS) ? result->gl_offs : 0;
    const size_t total = existing + offset + matches.size() + 1;
    char** next = static_cast<char**>(bionic_realloc(result->gl_pathv, total * sizeof(char*)));
    if (!next) return GLOB_NOSPACE;
    result->gl_pathv = next;
    size_t slot = existing + offset;
    if (flags & GLOB_DOOFFS && existing == 0) {
        for (size_t i = 0; i < offset; ++i) result->gl_pathv[i] = nullptr;
    }
    for (const auto& match : matches) {
        std::string value = match;
        if ((flags & GLOB_MARK) && is_directory(value)) value += '/';
        const size_t length = value.size() + 1;
        char* copy = static_cast<char*>(bionic_malloc(length));
        if (!copy) return GLOB_NOSPACE;
        std::memcpy(copy, value.c_str(), length);
        result->gl_pathv[slot++] = copy;
    }
    result->gl_pathv[slot] = nullptr;
    result->gl_pathc = existing + matches.size();
    result->gl_matchc += matches.size();
    return 0;
}

void bionic_globfree(bionic_glob_t* result) {
    if (!result || !result->gl_pathv) return;
    for (size_t i = 0; i < result->gl_pathc + result->gl_offs; ++i) {
        if (result->gl_pathv[i]) bionic_free(result->gl_pathv[i]);
    }
    bionic_free(result->gl_pathv);
    result->gl_pathv = nullptr;
    result->gl_pathc = 0;
    result->gl_matchc = 0;
    result->gl_offs = 0;
}
