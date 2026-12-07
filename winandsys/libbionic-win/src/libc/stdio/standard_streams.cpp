#include "libc/stdio_ext.h"
#include "libc/fcntl.h"
#include "libc/malloc.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/stat.h"
#include "libc/unistd.h"
#include "libc/wchar.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <string>

#include "libc/errno.h"

extern "C" BIONIC_CALL int bionic_fcntl_impl(int fd, int command, uintptr_t argument);

struct MemoryStream {
    std::unique_ptr<char[]> owned;
    char* data = nullptr;
    size_t capacity = 0, length = 0, position = 0;
    bool append = false;
};

struct StreamState {
    int access;
    bool owned;
    std::atomic<bool> failed{false};
    std::atomic<bool> eof{false};
    unsigned char pushback[4]{};
    size_t pushed = 0;
    std::unique_ptr<char[]> owned_buffer;
    char* buffer = nullptr;
    size_t buffer_capacity = 0;
    bool line_buffered = false;
    size_t buffered = 0;
    bionic_stream* next_buffered = nullptr;
    std::recursive_mutex io;
    MemoryStream memory;
    std::atomic<int> locking{FSETLOCKING_INTERNAL};

    StreamState(int mode, bool dynamic = false) : access(mode & O_ACCMODE), owned(dynamic) {}

    auto lock_io() {
        std::unique_lock lock(io, std::defer_lock);
        if (locking.load(std::memory_order_relaxed) == FSETLOCKING_INTERNAL) lock.lock();
        return lock;
    }
};

struct bionic_stream {
    // Keep the pre-API-23 FILE prefix and array stride visible to guest code.
    void* position = nullptr;
    int read_remaining = 0, write_remaining = 0;
    int abi_flags;
    int fd;
    unsigned char abi_buffer_and_callbacks[64]{};
    StreamState* state; // Bionic's extension pointer, at offset 88.
    unsigned char abi_tail[56]{};

    bionic_stream(int descriptor, StreamState* fields)
        : abi_flags(fields->access == O_RDONLY ? 4 : fields->access == O_WRONLY ? 8 : 16),
          fd(descriptor), state(fields) {}

    ~bionic_stream() {
        if (state->owned) delete state;
    }
};

static_assert(sizeof(bionic_stream) == 152 && alignof(bionic_stream) == 8);
static_assert(offsetof(bionic_stream, fd) == 20 && offsetof(bionic_stream, state) == 88);

namespace {
StreamState input_state(O_RDONLY), output_state(O_WRONLY), error_state(O_WRONLY);
}

extern "C" {
bionic_stream bionic_sF[]{{0, &input_state}, {1, &output_state}, {2, &error_state}};
}

namespace {
bionic_stream* allocate_stream(int descriptor, int flags) {
    auto fields = std::unique_ptr<StreamState>(new (std::nothrow) StreamState(flags, true));
    if (!fields) return nullptr;
    auto* stream = new (std::nothrow) bionic_stream(descriptor, fields.get());
    if (stream) fields.release();
    return stream;
}

std::mutex buffered_mutex;
bionic_stream* buffered_streams = nullptr;
constexpr size_t guest_bufsiz = 1024;

int64_t write_stream(bionic_stream& stream, const char* bytes, size_t size) {
    auto& memory = stream.state->memory;
    if (!memory.data) return write(stream.fd, bytes, size);
    if (!size) return 0;
    if (memory.append) memory.position = memory.length;
    const size_t available = memory.capacity - memory.position;
    const size_t terminator = bytes[size - 1] != '\0';
    if (available <= terminator) {
        errno = 28;
        return -1;
    }
    const auto amount = (std::min)(size, available - terminator);
    const bool terminate = bytes[amount - 1] != '\0';
    std::memmove(memory.data + memory.position, bytes, amount);
    memory.position += amount;
    if (memory.position >= memory.length) {
        if (terminate && memory.position < memory.capacity) memory.data[memory.position] = '\0';
        memory.length = memory.position;
    }
    return static_cast<int64_t>(amount);
}

int64_t seek_stream(bionic_stream& stream, int64_t offset, int origin) {
    auto& memory = stream.state->memory;
    if (!memory.data) return lseek(stream.fd, offset, origin);
    const int64_t start = origin == SEEK_SET ? 0 : origin == SEEK_CUR ?
        static_cast<int64_t>(memory.position) : static_cast<int64_t>(memory.length);
    if ((origin != SEEK_SET && origin != SEEK_CUR && origin != SEEK_END) ||
        (origin == SEEK_END && offset > 0) ||
        offset < -start || offset > static_cast<int64_t>(memory.capacity) - start) {
        errno = 22;
        return -1;
    }
    memory.position = static_cast<size_t>(start + offset);
    return start + offset;
}

// Called with the stream lock held.
int flush_output(bionic_stream& stream) {
    size_t written = 0;
    while (written < stream.state->buffered) {
        const auto amount = write_stream(stream, stream.state->buffer + written, stream.state->buffered - written);
        if (amount <= 0) {
            if (amount == 0) errno = 5;
            stream.state->buffered -= written;
            if (written) std::memmove(stream.state->buffer, stream.state->buffer + written, stream.state->buffered);
            stream.state->failed.store(true, std::memory_order_relaxed);
            return EOF;
        }
        written += static_cast<size_t>(amount);
    }
    stream.state->buffered = 0;
    return 0;
}

// Called with the registry lock held.
void remove_buffered(bionic_stream* stream) {
    for (auto** entry = &buffered_streams; *entry; entry = &(*entry)->state->next_buffered) {
        if (*entry != stream) continue;
        *entry = stream->state->next_buffered;
        stream->state->next_buffered = nullptr;
        break;
    }
}

int open_flags(const char* mode) {
    if (!mode) return -1;
    int flags;
    switch (*mode) {
    case 'r': flags = O_RDONLY; break;
    case 'w': flags = O_WRONLY | O_CREAT | O_TRUNC; break;
    case 'a': flags = O_WRONLY | O_CREAT | O_APPEND; break;
    default: return -1;
    }
    for (++mode; *mode; ++mode) {
        switch (*mode) {
        case '+': flags = (flags & ~O_ACCMODE) | O_RDWR; break;
        case 'b': break;
        case 'e': flags |= O_CLOEXEC; break;
        case 'x': flags |= O_EXCL; break;
        default: return -1;
        }
    }
    return flags;
}

// The caller holds the stream lock and supplies a nonempty output buffer.
int64_t read_stream(bionic_stream& stream, char* buffer, size_t size) {
    if (flush_output(stream) != 0) return -1;
    if (stream.state->access == O_WRONLY) {
        errno = 9;
        stream.state->failed.store(true, std::memory_order_relaxed);
        return -1;
    }
    if (stream.state->pushed) {
        *buffer = static_cast<char>(stream.state->pushback[--stream.state->pushed]);
        return 1;
    }
    if (stream.state->eof.load(std::memory_order_relaxed)) return 0;
    auto& memory = stream.state->memory;
    int64_t result;
    if (memory.data) {
        const auto available = memory.length - (std::min)(memory.position, memory.length);
        const auto amount = (std::min)(size, available);
        if (amount) std::memmove(buffer, memory.data + memory.position, amount);
        memory.position += amount;
        result = static_cast<int64_t>(amount);
    } else {
        result = read(stream.fd, buffer, size);
    }
    if (result == 0) stream.state->eof.store(true, std::memory_order_relaxed);
    if (result < 0) stream.state->failed.store(true, std::memory_order_relaxed);
    return result;
}
}

extern "C" {
bionic_stream* bionic_stdin = &bionic_sF[0];
bionic_stream* bionic_stdout = &bionic_sF[1];
bionic_stream* bionic_stderr = &bionic_sF[2];
}

int bionic_fileno(bionic_stream* stream) {
    if (stream->state->memory.data) errno = 9;
    return stream->fd;
}

bionic_stream* fmemopen(void* buffer, size_t capacity, const char* mode) {
    const int flags = open_flags(mode);
    if (flags == -1 || capacity > INT64_MAX) {
        errno = 22;
        return nullptr;
    }
    std::unique_ptr<bionic_stream> stream(allocate_stream(-1, flags));
    if (!stream) {
        errno = 12;
        return nullptr;
    }
    auto& memory = stream->state->memory;
    memory.capacity = capacity;
    memory.data = static_cast<char*>(buffer);
    if (!memory.data) {
        memory.owned.reset(new (std::nothrow) char[capacity ? capacity : 1]{});
        if (!memory.owned) {
            errno = 12;
            return nullptr;
        }
        memory.data = memory.owned.get();
    }
    if (flags & O_APPEND) {
        const auto* end = static_cast<const char*>(std::memchr(memory.data, 0, capacity));
        memory.position = memory.length = end ? static_cast<size_t>(end - memory.data) : capacity;
        memory.append = true;
    } else if (flags & O_TRUNC) {
        if (capacity) memory.data[0] = '\0';
    } else {
        memory.length = capacity;
    }
    return stream.release();
}

bionic_stream* bionic_fopen(const char* path, const char* mode) {
    const int flags = open_flags(mode);
    if (flags == -1) {
        errno = 22;
        return nullptr;
    }
    auto* stream = allocate_stream(-1, flags);
    if (!stream) {
        errno = 12;
        return nullptr;
    }
    stream->fd = open(path, flags, 0666);
    if (stream->fd >= 0) return stream;
    delete stream;
    return nullptr;
}

bionic_stream* bionic_fdopen(int fd, const char* mode) {
    const int flags = open_flags(mode);
    if (flags == -1) {
        errno = 22;
        return nullptr;
    }
    const int status = bionic_fcntl_impl(fd, F_GETFL, 0);
    if (status < 0) return nullptr;
    const int access = status & O_ACCMODE;
    if (access != O_RDWR && access != (flags & O_ACCMODE)) {
        errno = 22;
        return nullptr;
    }
    std::unique_ptr<bionic_stream> stream(allocate_stream(fd, flags));
    if (!stream) {
        errno = 12;
        return nullptr;
    }
    if ((flags & O_APPEND) && !(status & O_APPEND) &&
        bionic_fcntl_impl(fd, F_SETFL, status | O_APPEND) != 0) return nullptr;
    if ((flags & O_CLOEXEC) && bionic_fcntl_impl(fd, F_SETFD, FD_CLOEXEC) != 0) return nullptr;
    return stream.release();
}

int __fsetlocking(bionic_stream* stream, int type) {
    if (type == FSETLOCKING_QUERY) return stream->state->locking.load(std::memory_order_relaxed);
    if (type != FSETLOCKING_INTERNAL && type != FSETLOCKING_BYCALLER) bionic_abort();
    return stream->state->locking.exchange(type, std::memory_order_relaxed);
}

void bionic_flockfile(bionic_stream* stream) {
    stream->state->io.lock();
}

int bionic_ftrylockfile(bionic_stream* stream) {
    return stream->state->io.try_lock() ? 0 : 1;
}

void bionic_funlockfile(bionic_stream* stream) {
    stream->state->io.unlock();
}

int bionic_fclose(bionic_stream* stream) {
    int flush;
    {
        std::lock_guard registry(buffered_mutex);
        auto lock = stream->state->lock_io();
        flush = flush_output(*stream);
        remove_buffered(stream);
        stream->state->buffer = nullptr;
    }
    const int saved = errno;
    const int result = stream->state->memory.data ? 0 : close(stream->fd);
    if (stream->state->owned) delete stream;
    if (flush != 0) {
        errno = saved;
        return EOF;
    }
    return result;
}

bionic_stream* bionic_tmpfile() {
    try {
        const char* temp = bionic_getenv("TMPDIR");
        if (!temp) {
            const int saved = errno;
            if (mkdir("/data/local/tmp", 0700) != 0 && errno != 17) return nullptr;
            errno = saved;
        }
        std::string path = temp ? temp : "/data/local/tmp";
        path += "/tmp.XXXXXX";
        const int fd = mkstemp(path.data());
        if (fd < 0) return nullptr;
        if (unlink(path.c_str()) == 0) {
            if (auto* stream = bionic_fdopen(fd, "w+")) return stream;
        }
        const int saved = errno;
        close(fd);
        errno = saved;
        return nullptr;
    } catch (const std::bad_alloc&) {
        errno = 12;
        return nullptr;
    }
}

bionic_stream* bionic_tmpfile64() {
    return bionic_tmpfile();
}

int bionic_feof(bionic_stream* stream) {
    return stream->state->eof.load(std::memory_order_relaxed);
}

void bionic_clearerr(bionic_stream* stream) {
    auto lock = stream->state->lock_io();
    stream->state->failed.store(false, std::memory_order_relaxed);
    stream->state->eof.store(false, std::memory_order_relaxed);
}

size_t bionic_fread(void* data, size_t size, size_t count, bionic_stream* stream) {
    if (!size || !count) return 0;
    if (count > (std::numeric_limits<size_t>::max)() / size) {
        errno = 75;
        stream->state->failed.store(true, std::memory_order_relaxed);
        return 0;
    }
    auto* bytes = static_cast<char*>(data);
    const auto total = size * count;
    auto lock = stream->state->lock_io();
    size_t received = 0;
    while (received < total) {
        const auto result = read_stream(*stream, bytes + received, total - received);
        if (result <= 0) break;
        received += static_cast<size_t>(result);
    }
    return received / size;
}

int bionic_fgetc(bionic_stream* stream) {
    unsigned char byte;
    return bionic_fread(&byte, 1, 1, stream) == 1 ? byte : EOF;
}

char* bionic_fgets(char* buffer, int size, bionic_stream* stream) {
    if (size <= 0) return nullptr;
    auto lock = stream->state->lock_io();
    int copied = 0;
    while (copied < size - 1) {
        const auto result = read_stream(*stream, buffer + copied, 1);
        if (result < 0 || (result == 0 && !copied)) return nullptr;
        if (result == 0 || buffer[copied++] == '\n') break;
    }
    buffer[copied] = '\0';
    return buffer;
}

int bionic_ungetc(int ch, bionic_stream* stream) {
    if (ch == EOF || stream->state->access == O_WRONLY) return EOF;
    auto lock = stream->state->lock_io();
    if (stream->state->pushed) return EOF;
    stream->state->pushback[stream->state->pushed++] = static_cast<unsigned char>(ch);
    stream->state->eof.store(false, std::memory_order_relaxed);
    return stream->state->pushback[0];
}

static uint32_t read_wide(bionic_stream* stream) {
    bionic_mbstate_t state{};
    bionic_wchar_t value;
    for (;;) {
        char byte;
        const auto count = read_stream(*stream, &byte, 1);
        if (count <= 0) {
            if (count == 0 && !bionic_mbsinit(&state)) {
                errno = 84;
                stream->state->failed.store(true, std::memory_order_relaxed);
            }
            return UINT32_MAX;
        }
        const auto result = bionic_mbrtowc(&value, &byte, 1, &state);
        if (result == static_cast<size_t>(-2)) continue;
        if (result == static_cast<size_t>(-1)) {
            stream->state->failed.store(true, std::memory_order_relaxed);
            return UINT32_MAX;
        }
        return static_cast<uint32_t>(value);
    }
}

uint32_t bionic_fgetwc(bionic_stream* stream) {
    auto lock = stream->state->lock_io();
    return read_wide(stream);
}

int32_t* bionic_fgetws(int32_t* output, int size, bionic_stream* stream) {
    if (size <= 0) return nullptr;
    auto lock = stream->state->lock_io();
    int used = 0;
    while (used < size - 1) {
        const auto ch = read_wide(stream);
        if (ch == UINT32_MAX) {
            if (!used || bionic_ferror(stream)) return nullptr;
            break;
        }
        output[used++] = static_cast<int32_t>(ch);
        if (ch == '\n') break;
    }
    output[used] = 0;
    return output;
}

uint32_t bionic_fputwc(int32_t ch, bionic_stream* stream) {
    bionic_mbstate_t state{};
    char bytes[4];
    const auto size = bionic_wcrtomb(bytes, ch, &state);
    if (size == static_cast<size_t>(-1)) {
        stream->state->failed.store(true, std::memory_order_relaxed);
        return UINT32_MAX;
    }
    return bionic_fwrite(bytes, 1, size, stream) == size ? static_cast<uint32_t>(ch) : UINT32_MAX;
}

int bionic_fputws(const int32_t* text, bionic_stream* stream) {
    try {
        std::string bytes;
        bionic_mbstate_t state{};
        while (*text) {
            char encoded[4];
            const auto size = bionic_wcrtomb(encoded, *text++, &state);
            if (size == static_cast<size_t>(-1)) {
                stream->state->failed.store(true, std::memory_order_relaxed);
                return EOF;
            }
            bytes.append(encoded, size);
        }
        return bionic_fwrite(bytes.data(), 1, bytes.size(), stream) == bytes.size() ? 0 : EOF;
    } catch (const std::bad_alloc&) {
        errno = 12;
        stream->state->failed.store(true, std::memory_order_relaxed);
        return EOF;
    }
}

uint32_t bionic_ungetwc(uint32_t ch, bionic_stream* stream) {
    if (ch == UINT32_MAX || stream->state->access == O_WRONLY) return UINT32_MAX;
    auto lock = stream->state->lock_io();
    if (stream->state->pushed) return UINT32_MAX;
    bionic_mbstate_t state{};
    char bytes[4];
    const auto size = bionic_wcrtomb(bytes, static_cast<int32_t>(ch), &state);
    if (size == static_cast<size_t>(-1)) return UINT32_MAX;
    for (size_t index = size; index > 0; --index)
        stream->state->pushback[stream->state->pushed++] = static_cast<unsigned char>(bytes[index - 1]);
    stream->state->eof.store(false, std::memory_order_relaxed);
    return ch;
}

uint32_t bionic_getwchar() { return bionic_fgetwc(bionic_stdin); }
uint32_t bionic_putwchar(int32_t ch) { return bionic_fputwc(ch, bionic_stdout); }

int64_t getdelim(char** line, size_t* capacity, int delimiter, bionic_stream* stream) {
    if (!line || !capacity) {
        errno = 22;
        return -1;
    }

    auto lock = stream->state->lock_io();
    size_t length = 0;
    constexpr size_t max_length = INT64_MAX;
    constexpr size_t max_capacity = max_length + 1;
    for (;;) {
        if (length == max_length) {
            errno = 75;
            return -1;
        }
        if (!*line || *capacity < length + 2) {
            const size_t current = *line ? *capacity : 0;
            const size_t next = current < 128 ? 128 :
                (current > max_capacity / 2 ? max_capacity : current * 2);
            auto* resized = static_cast<char*>(bionic_realloc(*line, next));
            if (!resized) return -1;
            *line = resized;
            *capacity = next;
        }

        const auto result = read_stream(*stream, *line + length, 1);
        if (result < 0 || (result == 0 && length == 0)) return -1;
        if (result == 0) break;
        if (static_cast<unsigned char>((*line)[length++]) == static_cast<unsigned char>(delimiter))
            break;
    }
    (*line)[length] = '\0';
    return static_cast<int64_t>(length);
}

int64_t getline(char** line, size_t* capacity, bionic_stream* stream) {
    return getdelim(line, capacity, '\n', stream);
}

void bionic_rewind(bionic_stream* stream) {
    bionic_fseek(stream, 0, SEEK_SET);
    bionic_clearerr(stream);
}

void bionic_perror(const char* prefix) {
    const int error = errno;
    if (prefix && *prefix) {
        bionic_fputs(prefix, bionic_stderr);
        bionic_fputs(": ", bionic_stderr);
    }
    bionic_fputs(bionic_strerror(error), bionic_stderr);
    bionic_fputc('\n', bionic_stderr);
    errno = error;
}

int bionic_fseek(bionic_stream* stream, int64_t offset, int origin) {
    auto lock = stream->state->lock_io();
    if (flush_output(*stream) != 0) return -1;
    if (origin == SEEK_CUR && stream->state->pushed) {
        const auto position = seek_stream(*stream, 0, SEEK_CUR);
        if (position < 0) return -1;
        if (position > 0) {
            const auto rewind = (std::min)(position, static_cast<int64_t>(stream->state->pushed));
            if (offset < INT64_MIN + rewind) {
                errno = 22;
                return -1;
            }
            offset -= rewind;
        }
    }
    if (seek_stream(*stream, offset, origin) < 0) return -1;
    stream->state->pushed = 0;
    stream->state->eof.store(false, std::memory_order_relaxed);
    return 0;
}

int64_t bionic_ftell(bionic_stream* stream) {
    auto lock = stream->state->lock_io();
    const auto position = seek_stream(*stream, 0, SEEK_CUR);
    if (position >= 0 && stream->state->buffered) {
        if (position > INT64_MAX - static_cast<int64_t>(stream->state->buffered)) {
            errno = 75;
            return -1;
        }
        return position + static_cast<int64_t>(stream->state->buffered);
    }
    return position > 0 ? (std::max)(int64_t{0}, position - static_cast<int64_t>(stream->state->pushed))
                        : position;
}

int bionic_ferror(bionic_stream* stream) {
    return stream->state->failed.load(std::memory_order_relaxed);
}

int bionic_fflush(bionic_stream* stream) {
    if (stream) {
        auto lock = stream->state->lock_io();
        return flush_output(*stream);
    }
    std::lock_guard registry(buffered_mutex);
    int result = 0;
    for (auto* entry = buffered_streams; entry; entry = entry->state->next_buffered) {
        auto lock = entry->state->lock_io();
        if (flush_output(*entry) != 0) result = EOF;
    }
    return result;
}

int bionic_setvbuf(bionic_stream* stream, char* buffer, int mode, size_t size) {
    if (!stream || mode < 0 || mode > 2 || (buffer && size == 0 && mode != 2)) {
        errno = 22;
        return -1;
    }
    std::unique_ptr<char[]> storage;
    if (mode == 2) {
        buffer = nullptr;
        size = 0;
    } else if (!buffer) {
        if (!size) size = guest_bufsiz;
        storage.reset(new (std::nothrow) char[size]);
        if (!storage) {
            errno = 12;
            return -1;
        }
        buffer = storage.get();
    }
    std::lock_guard registry(buffered_mutex);
    auto lock = stream->state->lock_io();
    if (flush_output(*stream) != 0) return -1;
    remove_buffered(stream);
    stream->state->owned_buffer = std::move(storage);
    stream->state->buffer = buffer;
    stream->state->buffer_capacity = size;
    stream->state->line_buffered = mode == 1;
    if (buffer) {
        stream->state->next_buffered = buffered_streams;
        buffered_streams = stream;
    }
    return 0;
}

void bionic_setbuf(bionic_stream* stream, char* buffer) {
    bionic_setvbuf(stream, buffer, buffer ? 0 : 2, guest_bufsiz);
}

size_t bionic_fwrite(const void* data, size_t size, size_t count, bionic_stream* stream) {
    if (!size || !count) return 0;
    if (count > (std::numeric_limits<size_t>::max)() / size) {
        errno = 75;
        stream->state->failed.store(true, std::memory_order_relaxed);
        return 0;
    }
    const size_t total = size * count;
    const auto* bytes = static_cast<const char*>(data);
    auto lock = stream->state->lock_io();
    if (stream->state->access == O_RDONLY) {
        errno = 9;
        stream->state->failed.store(true, std::memory_order_relaxed);
        return 0;
    }
    size_t written = 0;
    while (written < total) {
        if (stream->state->buffer) {
            const auto capacity = stream->state->buffer_capacity;
            if (stream->state->buffered == capacity && flush_output(*stream) != 0) break;
            size_t chunk = (std::min)(total - written, capacity - stream->state->buffered);
            const void* newline = stream->state->line_buffered ? std::memchr(bytes + written, '\n', chunk) : nullptr;
            if (newline) chunk = static_cast<const char*>(newline) - (bytes + written) + 1;
            std::memcpy(stream->state->buffer + stream->state->buffered, bytes + written, chunk);
            stream->state->buffered += chunk;
            written += chunk;
            if (newline && flush_output(*stream) != 0) break;
            continue;
        }
        const auto result = write_stream(*stream, bytes + written, total - written);
        if (result <= 0) {
            if (result == 0) errno = 5;
            stream->state->failed.store(true, std::memory_order_relaxed);
            break;
        }
        written += static_cast<size_t>(result);
    }
    return written / size;
}

int bionic_fputs(const char* text, bionic_stream* stream) {
    const size_t size = std::strlen(text);
    return bionic_fwrite(text, 1, size, stream) == size ? 0 : EOF;
}

extern "C" BIONIC_CALL int bionic_putchar(int ch) {
    return bionic_fputc(ch, bionic_stdout);
}

int bionic_fputc(int ch, bionic_stream* stream) {
    const auto byte = static_cast<unsigned char>(ch);
    return bionic_fwrite(&byte, 1, 1, stream) == 1 ? byte : EOF;
}

int bionic_puts(const char* text) {
    try {
        std::string line(text);
        line.push_back('\n');
        return bionic_fwrite(line.data(), 1, line.size(), bionic_stdout) == line.size() ? 0 : EOF;
    } catch (const std::bad_alloc&) {
        errno = 12;
        return EOF;
    }
}
