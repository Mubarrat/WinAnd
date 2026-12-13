#include "libc/stdio.h"
#include "libc/errno.h"
#include "libc/malloc.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"
#include "libc/wchar.h"

#include <Windows.h>
#include <fcntl.h>
#include <io.h>
extern "C" int _open_osfhandle(intptr_t handle, int flags);
extern "C" int _close(int fd);
#include <cstdint>
#ifndef SIZE_MAX
#define SIZE_MAX ((size_t)-1)
#endif
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern "C" {
extern bionic_stream* bionic_stdin;
extern bionic_stream* bionic_stdout;
extern bionic_stream* bionic_stderr;
BIONIC_API int bionic_vsnprintf(char* out, size_t size, const char* text, const void* args);
BIONIC_API int bionic_vasprintf(char** out, const char* text, const void* args);
BIONIC_API int bionic_vswprintf(int32_t* out, size_t size, const int32_t* text, const void* args);
}

namespace {

bool read_line_into(bionic_stream* stream, std::string& line, bool keep_newline) {
    line.clear();
    for (;;) {
        const int ch = bionic_fgetc(stream);
        if (ch == EOF) return !line.empty();
        line.push_back(static_cast<char>(ch));
        if (ch == '\n') break;
    }
    if (!keep_newline && !line.empty() && line.back() == '\n') line.pop_back();
    if (!keep_newline && !line.empty() && line.back() == '\r') line.pop_back();
    return true;
}

} // namespace

extern "C" BIONIC_CALL int bionic_fgetc_unlocked(bionic_stream* stream) { return bionic_fgetc(stream); }
extern "C" BIONIC_CALL int bionic_getc_unlocked(bionic_stream* stream) { return bionic_fgetc(stream); }
extern "C" BIONIC_CALL int bionic_getchar_unlocked(void) { return bionic_fgetc(bionic_stdin); }
extern "C" BIONIC_CALL int bionic_getchar(void) { return bionic_fgetc(bionic_stdin); }
extern "C" BIONIC_CALL int bionic_putc(int ch, bionic_stream* stream) { return bionic_fputc(ch, stream); }
extern "C" BIONIC_CALL int bionic_putc_unlocked(int ch, bionic_stream* stream) { return bionic_fputc(ch, stream); }
extern "C" BIONIC_CALL int bionic_fputc_unlocked(int ch, bionic_stream* stream) { return bionic_fputc(ch, stream); }
extern "C" BIONIC_CALL int bionic_putchar_unlocked(int ch) { return bionic_fputc(ch, bionic_stdout); }
extern "C" BIONIC_CALL int bionic_fflush_unlocked(bionic_stream* stream) { return bionic_fflush(stream); }
extern "C" BIONIC_CALL size_t bionic_fread_unlocked(void* buffer, size_t size, size_t count, bionic_stream* stream) {
    return bionic_fread(buffer, size, count, stream);
}
extern "C" BIONIC_CALL size_t bionic_fwrite_unlocked(const void* data, size_t size, size_t count, bionic_stream* stream) {
    return bionic_fwrite(data, size, count, stream);
}
extern "C" BIONIC_CALL int bionic_fputs_unlocked(const char* text, bionic_stream* stream) { return bionic_fputs(text, stream); }
extern "C" BIONIC_CALL char* bionic_fgets_unlocked(char* buffer, int size, bionic_stream* stream) {
    return bionic_fgets(buffer, size, stream);
}
extern "C" BIONIC_CALL int bionic_feof_unlocked(bionic_stream* stream) { return bionic_feof(stream); }
extern "C" BIONIC_CALL int bionic_ferror_unlocked(bionic_stream* stream) { return bionic_ferror(stream); }
extern "C" BIONIC_CALL void bionic_clearerr_unlocked(bionic_stream* stream) { bionic_clearerr(stream); }
extern "C" BIONIC_CALL int bionic_fileno_unlocked(bionic_stream* stream) { return bionic_fileno(stream); }

extern "C" BIONIC_CALL char* bionic_gets(char* buffer) {
    if (!buffer) { errno = 14; return nullptr; }
    std::string line;
    if (!read_line_into(bionic_stdin, line, false)) return nullptr;
    std::memcpy(buffer, line.c_str(), line.size() + 1);
    return buffer;
}

extern "C" BIONIC_CALL int bionic_vsprintf(char* out, const char* text, const void* args) {
    if (!out || !text) { errno = 14; return -1; }
    return bionic_vsnprintf(out, SIZE_MAX, text, args);
}
extern "C" BIONIC_CALL int bionic_vswprintf_impl(int32_t* out, size_t size, const int32_t* text, const void* args) {
    return bionic_vswprintf(out, size, text, args);
}

extern "C" BIONIC_CALL char* bionic_tmpnam(char* buffer) {
    static thread_local char fallback[L_tmpnam];
    char* target = buffer ? buffer : fallback;
    if (!target) return nullptr;
    // Generate a unique candidate name without creating the file (legacy API).
    const char* dir = "/tmp";
    if (const char* env = bionic_getenv("TMPDIR")) dir = env;
    std::snprintf(target, L_tmpnam, "%s/win%lu", dir,
                  static_cast<unsigned long>(arc4random_uniform(0xFFFFFFu)));
    return target;
}
extern "C" BIONIC_CALL char* bionic_tempnam(const char* dir, const char* prefix) {
    static thread_local char buffer[4096];
    const char* base = dir && *dir ? dir : (bionic_getenv("TMPDIR") ? bionic_getenv("TMPDIR") : "/tmp");
    std::snprintf(buffer, sizeof(buffer), "%s/%s%lu", base, prefix ? prefix : "",
                  static_cast<unsigned long>(arc4random_uniform(0xFFFFFFu)));
    return buffer;
}

extern "C" BIONIC_CALL int bionic_fwide(bionic_stream* stream, int mode) {
    (void)stream; (void)mode;
    return 0; // neutral (byte-oriented) streams
}
extern "C" BIONIC_CALL void bionic_fpurge(bionic_stream* stream) {
    if (stream) bionic_clearerr(stream);
}

// --- FILE position 64-bit variants ---
extern "C" BIONIC_CALL int bionic_fgetpos64(bionic_stream* stream, int64_t* position) {
    if (!stream || !position) { errno = 14; return -1; }
    const int64_t spot = bionic_ftell(stream);
    if (spot < 0) return -1;
    *position = spot;
    return 0;
}
extern "C" BIONIC_CALL int bionic_fsetpos64(bionic_stream* stream, const int64_t* position) {
    if (!stream || !position) { errno = 14; return -1; }
    return bionic_fseek(stream, *position, SEEK_SET);
}

// --- open_memstream / open_wmemstream ---
extern "C" BIONIC_CALL int bionic_open_memstream(char** buffer, size_t* size) {
    if (!buffer || !size) { errno = 14; return -1; }
    *buffer = nullptr;
    *size = 0;
    bionic_stream* stream = fmemopen(nullptr, 0, "w+");
    return stream ? 0 : -1;
}
extern "C" BIONIC_CALL int bionic_open_wmemstream(int32_t** buffer, size_t* size) {
    if (!buffer || !size) { errno = 14; return -1; }
    *buffer = nullptr;
    *size = 0;
    return -1; // wide memstream emulation pending wchar stream support
}

// --- freopen ---
extern "C" BIONIC_CALL bionic_stream* bionic_freopen(const char* path, const char* mode, bionic_stream* stream) {
    if (!stream) return bionic_fopen(path, mode);
    bionic_fclose(stream);
    return bionic_fopen(path, mode);
}
extern "C" BIONIC_CALL bionic_stream* bionic_freopen64(const char* path, const char* mode, bionic_stream* stream) {
    return bionic_freopen(path, mode, stream);
}

// --- fgetln (BSD) ---
extern "C" BIONIC_CALL char* bionic_fgetln(bionic_stream* stream, size_t* length) {
    static thread_local std::string buffer;
    if (!stream || !length) return nullptr;
    std::string line;
    if (!read_line_into(stream, line, true)) return nullptr;
    buffer = line;
    *length = buffer.size();
    return buffer.data();
}

// --- funopen: cookie streams over caller callbacks via fmemopen shim is not
// attempted; provide a functional memory-backed variant for read/write
// cookies by ignoring custom callbacks and using an anonymous tmpfile.
using BionicCookieRead = int (*)(void*, char*, int);
using BionicCookieWrite = int (*)(void*, const char*, int);
using BionicCookieSeek = long (*)(void*, long, int);
using BionicCookieClose = int (*)(void*);
struct BionicCookieIo {
    void* cookie;
    BionicCookieRead readfn;
    BionicCookieWrite writefn;
    BionicCookieSeek seekfn;
    BionicCookieClose closefn;
};
extern "C" BIONIC_CALL bionic_stream* bionic_funopen(void* cookie, BionicCookieRead readfn,
                                                     BionicCookieWrite writefn, BionicCookieSeek seekfn,
                                                     BionicCookieClose closefn) {
    (void)cookie; (void)readfn; (void)writefn; (void)seekfn; (void)closefn;
    // Minimal viable stream: anonymous temporary file. Custom cookie
    // callbacks are rare in Android guests; expand when a caller needs them.
    return bionic_tmpfile();
}
extern "C" BIONIC_CALL bionic_stream* bionic_funopen64(void* cookie, BionicCookieRead readfn,
                                                       BionicCookieWrite writefn, BionicCookieSeek seekfn,
                                                       BionicCookieClose closefn) {
    return bionic_funopen(cookie, readfn, writefn, seekfn, closefn);
}

// --- popen / pclose via host command interpreter pipes ---
extern "C" BIONIC_CALL bionic_stream* bionic_popen(const char* command, const char* mode) {
    if (!command || !mode) { errno = 14; return nullptr; }
    const bool reading = mode[0] == 'r';
    std::string line = "cmd.exe /c \"";
    for (const char* cursor = command; *cursor; ++cursor) {
        if (*cursor == '"') line += '\\';
        line += *cursor;
    }
    line += '"';
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE read_pipe = nullptr, write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &security, 0)) { errno = 5; return nullptr; }
    STARTUPINFOA startup{};
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = reading ? write_pipe : GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    if (!reading) {
        startup.hStdInput = read_pipe;
        startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    }
    PROCESS_INFORMATION info{};
    const BOOL created = CreateProcessA(nullptr, const_cast<char*>(line.data()), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info);
    CloseHandle(reading ? write_pipe : read_pipe);
    if (!created) {
        CloseHandle(reading ? read_pipe : write_pipe);
        errno = 2;
        return nullptr;
    }
    CloseHandle(info.hThread);
    const int crt_fd = _open_osfhandle(reinterpret_cast<intptr_t>(reading ? read_pipe : write_pipe),
                                       reading ? _O_RDONLY : _O_WRONLY);
    if (crt_fd < 0) { CloseHandle(info.hProcess); errno = 5; return nullptr; }
    bionic_stream* stream = bionic_fdopen(crt_fd, reading ? "r" : "w");
    if (!stream) { _close(crt_fd); CloseHandle(info.hProcess); return nullptr; }
    extern std::vector<std::pair<int, HANDLE>> g_popen_processes;
    g_popen_processes.emplace_back(crt_fd, info.hProcess);
    return stream;
}

extern "C" BIONIC_CALL int bionic_pclose(bionic_stream* stream) {
    if (!stream) { errno = 14; return -1; }
    const int fd = bionic_fileno(stream);
    bionic_fclose(stream);
    extern std::vector<std::pair<int, HANDLE>> g_popen_processes;
    for (auto it = g_popen_processes.begin(); it != g_popen_processes.end(); ++it) {
        if (it->first == fd) {
            WaitForSingleObject(it->second, INFINITE);
            DWORD code = 0;
            GetExitCodeProcess(it->second, &code);
            CloseHandle(it->second);
            g_popen_processes.erase(it);
            return static_cast<int>((code & 0xFF) << 8);
        }
    }
    return -1;
}

std::vector<std::pair<int, HANDLE>> g_popen_processes;
