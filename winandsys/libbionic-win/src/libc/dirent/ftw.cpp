#include "libc/ftw.h"
#include "libc/guest_callback.h"
#include "libc/dirent.h"
#include "libc/errno.h"

#include <algorithm>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

int fail(int error) {
    errno = error;
    return -1;
}

template <typename Callback>
int walk(const std::string& path, int depth, int flags, uint64_t root_device,
         std::set<std::pair<uint64_t, uint64_t>>& visited, Callback& callback) {
    if (path.size() >= 4096) return fail(36);
    const auto slash = path.find_last_of('/');
    FTW position{slash == path.npos ? 0 : static_cast<int>(slash + 1), depth};
    struct stat info{};
    const bool physical = (flags & FTW_PHYS) != 0;
    if ((physical ? lstat(path.c_str(), &info) : stat(path.c_str(), &info)) != 0) {
        const int error = errno;
        if (!physical && (error == 2 || error == 20) &&
            lstat(path.c_str(), &info) == 0 && S_ISLNK(info.st_mode))
            return callback(path.c_str(), &info, FTW_SLN, &position);
        if (depth == 0 && error != 13) return fail(error);
        return callback(path.c_str(), &info, FTW_NS, &position);
    }
    if (depth == 0) root_device = info.st_dev;
    if ((flags & FTW_MOUNT) && root_device != info.st_dev) return 0;
    if (!S_ISDIR(info.st_mode))
        return callback(path.c_str(), &info, S_ISLNK(info.st_mode) ? FTW_SL : FTW_F, &position);
    if (info.st_ino && !visited.emplace(info.st_dev, info.st_ino).second) return 0;

    std::unique_ptr<DIR, decltype(&closedir)> directory(opendir(path.c_str()), closedir);
    if (!directory) {
        if (errno != 13) return -1;
        return callback(path.c_str(), &info, FTW_DNR, &position);
    }
    if (!(flags & FTW_DEPTH)) {
        if (const int result = callback(path.c_str(), &info, FTW_D, &position)) return result;
    }
    // Snapshot names so recursive traversal always uses at most one directory descriptor.
    std::vector<std::string> children;
    for (;;) {
        dirent item{};
        dirent* result = nullptr;
        if (const int error = readdir_r(directory.get(), &item, &result)) return fail(error);
        if (!result) break;
        const std::string_view name(item.d_name);
        if (name != "." && name != "..") children.emplace_back(name);
    }
    directory.reset();
    const auto prefix = path.ends_with('/') ? path : path + '/';
    for (const auto& child : children)
        if (const int result = walk(prefix + child, depth + 1, flags, root_device, visited, callback))
            return result;
    return (flags & FTW_DEPTH) ? callback(path.c_str(), &info, FTW_DP, &position) : 0;
}

template <typename Callback>
int start_walk(const char* path, int max_fds, int flags, Callback callback) {
    if (!path) return fail(14);
    if (!*path) return fail(2);
    if (max_fds < 1 || flags & ~(FTW_PHYS | FTW_MOUNT | FTW_DEPTH | FTW_CHDIR)) return fail(22);
    if (flags & FTW_CHDIR) return fail(95);
    try {
        std::string root(path);
        while (root.size() > 1 && root.ends_with('/')) root.pop_back();
        std::set<std::pair<uint64_t, uint64_t>> visited;
        return walk(root, 0, flags, 0, visited, callback);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

} // namespace

int nftw(const char* path, bionic_nftw_callback callback, int max_fds, int flags) {
    if (!callback) return fail(14);
    return start_walk(path, max_fds, flags,
        [callback](const char* item, const struct stat* info, int type, FTW* position) {
            int result = -1;
            if (!winand_invoke_guest_callback(callback, result, item, info, type, position))
                return fail(14);
            return result;
        });
}

int ftw(const char* path, bionic_ftw_callback callback, int max_fds) {
    if (!callback) return fail(14);
    return start_walk(path, max_fds, 0,
        [callback](const char* item, const struct stat* info, int type, FTW*) {
            int result = -1;
            if (!winand_invoke_guest_callback(callback, result, item, info, type))
                return fail(14);
            return result;
        });
}
