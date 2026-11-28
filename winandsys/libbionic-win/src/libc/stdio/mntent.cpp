#include "libc/mntent.h"
#include "libc/malloc.h"
#include "libc/stdlib.h"
#include "libc/errno.h"

#include <memory>
#include <string>

namespace {

bool field_separator(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

char* mount_field(char*& cursor) {
    while (field_separator(*cursor)) ++cursor;
    if (!*cursor || *cursor == '#') return nullptr;
    auto* field = cursor;
    auto* output = field;
    while (*cursor && !field_separator(*cursor)) {
        if (*cursor == '\\' && cursor[1] >= '0' && cursor[1] <= '3' &&
            cursor[2] >= '0' && cursor[2] <= '7' && cursor[3] >= '0' && cursor[3] <= '7') {
            const auto value = (cursor[1] - '0') * 64 + (cursor[2] - '0') * 8 + cursor[3] - '0';
            if (value) {
                *output++ = static_cast<char>(value);
                cursor += 4;
                continue;
            }
        }
        *output++ = *cursor++;
    }
    if (*cursor) ++cursor;
    *output = '\0';
    return field;
}

} // namespace

bionic_stream* setmntent(const char* path, const char* mode) {
    return bionic_fopen(path, mode);
}

int endmntent(bionic_stream* stream) {
    if (stream) bionic_fclose(stream);
    return 1;
}

mntent* getmntent(bionic_stream* stream) {
    thread_local std::string storage;
    thread_local mntent result{};
    try {
        for (;;) {
            char* line = nullptr;
            size_t capacity = 0;
            const auto length = getline(&line, &capacity, stream);
            const std::unique_ptr<char, decltype(&bionic_free)> owned(line, bionic_free);
            if (length < 0) return nullptr;
            storage.assign(line, static_cast<size_t>(length));
            char* cursor = storage.data();
            mntent entry{};
            entry.mnt_fsname = mount_field(cursor);
            entry.mnt_dir = mount_field(cursor);
            entry.mnt_type = mount_field(cursor);
            entry.mnt_opts = mount_field(cursor);
            if (!entry.mnt_opts) continue;
            if (const auto* frequency = mount_field(cursor)) entry.mnt_freq = atoi(frequency);
            if (const auto* pass = mount_field(cursor)) entry.mnt_passno = atoi(pass);
            result = entry;
            return &result;
        }
    } catch (const std::bad_alloc&) {
        errno = 12;
        return nullptr;
    }
}
