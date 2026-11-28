#include "libc/sys/uio.h"
#include "libc/unistd.h"

#include <Windows.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <span>

#include "libc/errno.h"

namespace {

constexpr int kMaxVectors = 1024;
constexpr size_t kMaxTransfer = 0x7ffff000;

int64_t fail(int error) {
    errno = error;
    return -1;
}

int64_t vector_io(int fd, const iovec* buffers, int count, bool writing, bool positioned,
                  int64_t offset) {
    if (count < 0 || count > kMaxVectors || (positioned && offset < 0)) return fail(22);
    if (count && !buffers) return fail(14);

    size_t total = 0;
    const iovec* first = nullptr;
    int nonempty = 0;
    for (int i = 0; i < count; ++i) {
        const auto& buffer = buffers[i];
        if (buffer.iov_len == 0) continue;
        if (!buffer.iov_base) return fail(14);
        if (buffer.iov_len > static_cast<size_t>(INT64_MAX) - total) return fail(22);
        total += buffer.iov_len;
        if (!first) first = &buffer;
        ++nonempty;
    }
    total = (std::min)(total, kMaxTransfer);

    const auto transfer = [&](void* buffer) {
        if (writing) return positioned ? pwrite64(fd, buffer, total, offset) :
                                          write(fd, buffer, total);
        return positioned ? pread64(fd, buffer, total, offset) : read(fd, buffer, total);
    };
    if (nonempty <= 1) return transfer(first ? first->iov_base : nullptr);

    try {
        // Keep one descriptor operation so pipe writes and datagrams preserve
        // their boundaries across vectors.
        auto contiguous = std::make_unique_for_overwrite<unsigned char[]>(total);
        if (writing) {
            size_t copied = 0;
            for (int i = 0; i < count && copied < total; ++i) {
                const size_t length = (std::min)(buffers[i].iov_len, total - copied);
                if (length) std::memcpy(contiguous.get() + copied, buffers[i].iov_base, length);
                copied += length;
            }
        }
        const int64_t transferred = transfer(contiguous.get());
        if (!writing && transferred > 0) {
            size_t copied = 0;
            const auto received = static_cast<size_t>(transferred);
            for (int i = 0; i < count && copied < received; ++i) {
                const size_t length = (std::min)(buffers[i].iov_len, received - copied);
                if (length) std::memcpy(buffers[i].iov_base, contiguous.get() + copied, length);
                copied += length;
            }
        }
        return transferred;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

} // namespace

int64_t readv(int fd, const iovec* buffers, int count) {
    return vector_io(fd, buffers, count, false, false, 0);
}

int64_t writev(int fd, const iovec* buffers, int count) {
    return vector_io(fd, buffers, count, true, false, 0);
}

int64_t process_vm_readv(int pid, const iovec* local, unsigned long long local_count,
                         const iovec* remote, unsigned long long remote_count, unsigned long long flags) {
    if (flags || local_count > kMaxVectors || remote_count > kMaxVectors) return fail(22);
    if (!local_count || !remote_count) return 0;
    if (!local || !remote) return fail(14);
    if (pid != getpid()) return fail(pid <= 0 ? 3 : 1);
    for (const auto vectors : {std::span(local, static_cast<size_t>(local_count)),
                               std::span(remote, static_cast<size_t>(remote_count))}) {
        size_t length = 0;
        for (const auto& vector : vectors) {
            if (vector.iov_len > static_cast<size_t>(INT64_MAX) - length) return fail(22);
            length += vector.iov_len;
        }
    }

    size_t in_index = 0, out_index = 0, in_offset = 0, out_offset = 0, total = 0;
    while (in_index < remote_count && out_index < local_count && total < kMaxTransfer) {
        const auto& in = remote[in_index];
        const auto& out = local[out_index];
        if (in_offset == in.iov_len) { ++in_index; in_offset = 0; continue; }
        if (out_offset == out.iov_len) { ++out_index; out_offset = 0; continue; }
        const auto source = reinterpret_cast<uintptr_t>(in.iov_base);
        const auto destination = reinterpret_cast<uintptr_t>(out.iov_base);
        const auto length = (std::min)({in.iov_len - in_offset, out.iov_len - out_offset, kMaxTransfer - total});
        if (!source || !destination || in_offset > UINTPTR_MAX - source ||
            out_offset > UINTPTR_MAX - destination)
            return total ? static_cast<int64_t>(total) : fail(14);
        SIZE_T copied = 0;
        const auto ok = ReadProcessMemory(GetCurrentProcess(),
            reinterpret_cast<const void*>(source + in_offset),
            reinterpret_cast<void*>(destination + out_offset), length, &copied);
        total += copied;
        if (!ok || copied != length) return total ? static_cast<int64_t>(total) : fail(14);
        in_offset += copied;
        out_offset += copied;
    }
    return static_cast<int64_t>(total);
}

int64_t preadv64(int fd, const iovec* buffers, int count, int64_t offset) {
    return vector_io(fd, buffers, count, false, true, offset);
}

int64_t pwritev64(int fd, const iovec* buffers, int count, int64_t offset) {
    return vector_io(fd, buffers, count, true, true, offset);
}

int64_t preadv(int fd, const iovec* buffers, int count, int64_t offset) {
    return preadv64(fd, buffers, count, offset);
}

int64_t pwritev(int fd, const iovec* buffers, int count, int64_t offset) {
    return pwritev64(fd, buffers, count, offset);
}

int64_t preadv64v2(int fd, const iovec* buffers, int count, int64_t offset, int flags) {
    if (flags) return fail(95);
    return vector_io(fd, buffers, count, false, offset != -1, offset);
}

int64_t pwritev64v2(int fd, const iovec* buffers, int count, int64_t offset, int flags) {
    if (flags) return fail(95);
    return vector_io(fd, buffers, count, true, offset != -1, offset);
}

int64_t preadv2(int fd, const iovec* buffers, int count, int64_t offset, int flags) {
    return preadv64v2(fd, buffers, count, offset, flags);
}

int64_t pwritev2(int fd, const iovec* buffers, int count, int64_t offset, int flags) {
    return pwritev64v2(fd, buffers, count, offset, flags);
}
