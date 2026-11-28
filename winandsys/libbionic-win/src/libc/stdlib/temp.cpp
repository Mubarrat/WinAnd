#include "libc/stdlib.h"
#include "libc/fcntl.h"
#include "libc/sys/stat.h"

#include <cstring>
#include "libc/errno.h"

namespace {

constexpr char alphabet[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";

int create_temporary(char* pattern, int suffix, int flags, bool directory) {
    if (!pattern || suffix < 0 || (flags & ~(O_APPEND | O_CLOEXEC))) {
        errno = 22;
        return -1;
    }
    const auto length = std::strlen(pattern);
    const auto suffix_length = static_cast<size_t>(suffix);
    if (suffix_length > length || length - suffix_length < 6 ||
        std::strchr(pattern + length - suffix_length, '/')) {
        errno = 22;
        return -1;
    }
    char* random = pattern + length - suffix_length - 6;
    if (std::memcmp(random, "XXXXXX", 6) != 0) {
        errno = 22;
        return -1;
    }
    for (int attempt = 0; attempt < 256; ++attempt) {
        for (int index = 0; index < 6; ++index)
            random[index] = alphabet[arc4random_uniform(sizeof(alphabet) - 1)];
        const int result = directory ? mkdir(pattern, 0700)
            : open(pattern, O_RDWR | O_CREAT | O_EXCL | flags, 0600);
        if (result >= 0) return result;
        if (errno != 17) break;
    }
    std::memcpy(random, "XXXXXX", 6);
    return -1;
}

} // namespace

char* mkdtemp(char* pattern) {
    return create_temporary(pattern, 0, 0, true) == 0 ? pattern : nullptr;
}

int mkostemps(char* pattern, int suffix, int flags) {
    return create_temporary(pattern, suffix, flags, false);
}

int mkostemps64(char* pattern, int suffix, int flags) {
    return mkostemps(pattern, suffix, flags);
}

int mkostemp(char* pattern, int flags) {
    return mkostemps(pattern, 0, flags);
}

int mkostemp64(char* pattern, int flags) {
    return mkostemp(pattern, flags);
}

int mkstemps(char* pattern, int suffix) {
    return mkostemps(pattern, suffix, 0);
}

int mkstemps64(char* pattern, int suffix) {
    return mkstemps(pattern, suffix);
}

int mkstemp(char* pattern) {
    return mkostemps(pattern, 0, 0);
}

int mkstemp64(char* pattern) {
    return mkstemp(pattern);
}
