#define _CRT_SECURE_NO_WARNINGS
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <list>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "libc/bionic_config.h"
#include "libc/stdlib.h"
#include "libc/errno.h"

namespace {
char** process_environment() {
    return _environ;
}

std::mutex environment_mutex;
// Keep strings returned by getenv valid across later setenv calls.
std::list<std::string> environment_values;
std::vector<char*> environment_entries;

bool matches_exact(const char* entry, std::string_view name) {
    const std::string_view text(entry);
    return text.size() > name.size() && text[name.size()] == '=' && text.starts_with(name);
}

bool matches_host(const char* entry, std::string_view name) {
    // Initial host entries use Windows case-insensitive names (SYSTEMROOT);
    // entries added via setenv keep guest-visible case-sensitive names.
    const std::string_view text(entry);
    if (text.size() <= name.size() || text[name.size()] != '=') return false;
    for (size_t i = 0; i < name.size(); ++i) {
        const auto left = static_cast<unsigned char>(text[i]);
        const auto right = static_cast<unsigned char>(name[i]);
        if (std::tolower(left) != std::tolower(right)) return false;
    }
    return true;
}

bool matches(const char* entry, std::string_view name, bool allow_host_case) {
    return matches_exact(entry, name) || (allow_host_case && matches_host(entry, name));
}
}

extern "C" {
char** bionic_environ = process_environment();
}

char* bionic_getenv(const char* name) {
    if (!name || !*name || std::strchr(name, '=')) return nullptr;
    const std::lock_guard lock(environment_mutex);
    const std::string_view key(name);
    // Config-published guest extras (bionic.environment) win over inherited
    // host variables of the same name. Storage lives in environment_values
    // so pointers stay valid across calls.
    for (const auto& [extra_name, extra_value] : bionic::guest_environment_extras()) {
        if (extra_name == name) {
            std::string assignment = extra_name + "=" + extra_value;
            environment_values.push_back(std::move(assignment));
            const std::string& stored = environment_values.back();
            return const_cast<char*>(stored.data() + key.size() + 1);
        }
    }
    // Guest-set entries (environment_entries) match exactly first; the
    // initial host block falls back to Windows-insensitive matching so
    // SystemRoot resolves SYSTEMROOT before any setenv has run.
    for (auto** entry = bionic_environ; entry && *entry; ++entry) {
        if (matches_exact(*entry, key)) {
            const std::string_view text(*entry);
            return const_cast<char*>(text.data() + key.size() + 1);
        }
    }
    const bool has_guest_entries = !environment_entries.empty();
    if (!has_guest_entries) {
        for (auto** entry = bionic_environ; entry && *entry; ++entry) {
            if (matches_host(*entry, key)) return *entry + key.size() + 1;
        }
    }
    return nullptr;
}

int setenv(const char* name, const char* value, int overwrite) {
    if (!name || !*name || std::strchr(name, '=') || !value) {
        errno = 22;
        return -1;
    }
    const std::lock_guard lock(environment_mutex);
    try {
        const std::string_view key(name);
        std::vector<char*> next;
        size_t position = 0;
        bool found = false;
        for (auto** entry = bionic_environ; entry && *entry; ++entry) {
            if (matches(*entry, key, environment_entries.empty())) {
                if (!overwrite) return 0;
                if (!found) position = next.size();
                found = true;
                continue;
            }
            next.push_back(*entry);
        }
        if (!found) position = next.size();
        next.insert(next.begin() + position, nullptr);
        next.push_back(nullptr);
        std::string assignment(name);
        assignment += '=';
        assignment += value;
        environment_values.push_back(std::move(assignment));
        next[position] = environment_values.back().data();
        environment_entries.swap(next);
        bionic_environ = environment_entries.data();
        return 0;
    } catch (const std::bad_alloc&) {
        errno = 12;
        return -1;
    }
}

int bionic_unsetenv(const char* name) {
    if (!name || !*name || std::strchr(name, '=')) {
        errno = 22;
        return -1;
    }
    const std::lock_guard lock(environment_mutex);
    try {
        const std::string_view key(name);
        std::vector<char*> next;
        for (auto** entry = bionic_environ; entry && *entry; ++entry) {
            if (!matches(*entry, key, environment_entries.empty())) next.push_back(*entry);
        }
        next.push_back(nullptr);
        environment_entries.swap(next);
        bionic_environ = environment_entries.data();
        return 0;
    } catch (const std::bad_alloc&) {
        errno = 12;
        return -1;
    }
}

char* secure_getenv(const char* name) {
    // Windows launches the host with its final token and environment.
    return bionic_getenv(name);
}
