#include "libc/dirent.h"
#include "libc/fcntl.h"
#include "libc/unistd.h"
#include "libc/guest_callback.h"

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>
#include <vector>

#include "libc/errno.h"

namespace {

int fail(int error) {
    errno = error;
    return -1;
}

struct GuestCallbackFailure final {};

template<typename Entry, typename Filter, typename Compare>
int scan(int dirfd, const char* path, Entry*** output, Filter filter, Compare compare) {
    if (!output) return fail(14);
    const int saved = errno;
    const int fd = openat(dirfd, path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    std::unique_ptr<DIR, decltype(&closedir)> directory(fdopendir(fd), closedir);
    if (!directory) {
        const int error = errno;
        close(fd);
        return fail(error);
    }

    try {
        using OwnedEntry = std::unique_ptr<Entry, decltype(&std::free)>;
        std::vector<OwnedEntry> entries;
        for (;;) {
            Entry item{};
            Entry* result = nullptr;
            int error;
            if constexpr (std::is_same_v<Entry, dirent>) {
                error = readdir_r(directory.get(), &item, &result);
            } else {
                error = readdir64_r(directory.get(), &item, &result);
            }
            if (error) return fail(error);
            if (!result) break;
            if (filter) {
                int accepted = 0;
                if (!winand_invoke_guest_callback(filter, accepted, &item))
                    return fail(14);
                if (!accepted) continue;
            }
            if (entries.size() == INT_MAX) return fail(75);
            OwnedEntry entry(static_cast<Entry*>(std::malloc(sizeof(Entry))), std::free);
            if (!entry) return fail(12);
            *entry = item;
            entries.push_back(std::move(entry));
        }
        directory.reset();
        if (compare) {
            try {
                std::sort(entries.begin(), entries.end(), [&](const OwnedEntry& left, const OwnedEntry& right) {
                    const Entry* lhs = left.get();
                    const Entry* rhs = right.get();
                    int order = 0;
                    if (!winand_invoke_guest_callback(compare, order, &lhs, &rhs))
                        throw GuestCallbackFailure{};
                    return order < 0;
                });
            } catch (const GuestCallbackFailure&) {
                return fail(14);
            }
        }
        const size_t slots = (std::max)(entries.size(), size_t{1});
        auto* result = static_cast<Entry**>(std::malloc(slots * sizeof(Entry*)));
        if (!result) return fail(12);
        for (size_t i = 0; i < entries.size(); ++i) result[i] = entries[i].release();
        *output = result;
        errno = saved;
        return static_cast<int>(entries.size());
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

} // namespace

int alphasort(const struct dirent** left, const struct dirent** right) {
    return std::strcmp((*left)->d_name, (*right)->d_name);
}

int alphasort64(const struct dirent64** left, const struct dirent64** right) {
    return std::strcmp((*left)->d_name, (*right)->d_name);
}

int scandirat(int dirfd, const char* path, struct dirent*** entries, bionic_dirent_filter filter,
               bionic_dirent_compare compare) {
    return scan(dirfd, path, entries, filter, compare);
}

int scandirat64(int dirfd, const char* path, struct dirent64*** entries,
                 bionic_dirent64_filter filter, bionic_dirent64_compare compare) {
    return scan(dirfd, path, entries, filter, compare);
}

int scandir(const char* path, struct dirent*** entries, bionic_dirent_filter filter,
             bionic_dirent_compare compare) {
    return scandirat(AT_FDCWD, path, entries, filter, compare);
}

int scandir64(const char* path, struct dirent64*** entries, bionic_dirent64_filter filter,
               bionic_dirent64_compare compare) {
    return scandirat64(AT_FDCWD, path, entries, filter, compare);
}
