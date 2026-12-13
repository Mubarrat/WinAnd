#include "libc/err.h"
#include "libc/error.h"

#include <Windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "libc/errno.h"
#include "libc/string.h"

extern "C" int bionic_vsnprintf(char* out, size_t size, const char* text, const void* args);

namespace {

std::string program_name() {
    char buffer[256]{};
    const DWORD length = GetModuleFileNameA(nullptr, buffer, static_cast<DWORD>(sizeof(buffer)));
    if (!length) return "winand";
    std::string path(buffer, length);
    const size_t slash = path.find_last_of("/\\");
    if (slash != std::string::npos) path = path.substr(slash + 1);
    return path;
}

void print_prefix() {
    std::fprintf(stderr, "%s", program_name().c_str());
}

std::string format_guest(const char* fmt, const void* args) {
    if (!fmt) return {};
    char buffer[1024];
    const int written = bionic_vsnprintf(buffer, sizeof(buffer), fmt, args);
    if (written < 0) return {};
    if (static_cast<size_t>(written) < sizeof(buffer))
        return std::string(buffer, static_cast<size_t>(written));
    std::string large(static_cast<size_t>(written) + 1, '\0');
    if (bionic_vsnprintf(large.data(), large.size(), fmt, args) < 0) return {};
    large.resize(static_cast<size_t>(written));
    return large;
}

std::mutex error_mutex;
std::string last_location;

} // namespace

extern "C" void (BIONIC_CALL *bionic_error_print_progname)(void) = nullptr;
extern "C" unsigned int bionic_error_message_count = 0;
extern "C" int bionic_error_one_per_line = 0;

void bionic_vwarn(const char* fmt, const void* args) {
    const int saved = errno;
    const std::string message = format_guest(fmt, args);
    print_prefix();
    if (!message.empty()) std::fprintf(stderr, ": %s", message.c_str());
    std::fprintf(stderr, ": %s\n", bionic_strerror(saved));
}

void bionic_vwarnx(const char* fmt, const void* args) {
    const std::string message = format_guest(fmt, args);
    print_prefix();
    if (!message.empty()) std::fprintf(stderr, ": %s", message.c_str());
    std::fprintf(stderr, "\n");
}

extern "C" BIONIC_CALL void bionic_verr_impl(int status, const char* fmt, const void* args) {
    bionic_vwarn(fmt, args);
    std::exit(status);
}

extern "C" BIONIC_CALL void bionic_verrx_impl(int status, const char* fmt, const void* args) {
    bionic_vwarnx(fmt, args);
    std::exit(status);
}

extern "C" BIONIC_CALL void bionic_verr(int status, const char* fmt, const void* args) {
    bionic_verr_impl(status, fmt, args);
}

extern "C" BIONIC_CALL void bionic_verrx(int status, const char* fmt, const void* args) {
    bionic_verrx_impl(status, fmt, args);
}

extern "C" BIONIC_CALL void bionic_error_impl(int status, int errnum, const char* fmt, const void* args) {
    const std::string message = format_guest(fmt, args);
    {
        std::lock_guard lock(error_mutex);
        ++bionic_error_message_count;
    }
    if (bionic_error_print_progname) {
        bionic_error_print_progname();
    } else {
        print_prefix();
    }
    if (!message.empty()) std::fprintf(stderr, ": %s", message.c_str());
    if (errnum != 0) std::fprintf(stderr, ": %s", bionic_strerror(errnum));
    std::fprintf(stderr, "\n");
    if (status != 0) std::exit(status);
}

extern "C" BIONIC_CALL void bionic_error_at_line_impl(int status, int errnum, const char* filename,
                                                      unsigned int line, const char* fmt, const void* args) {
    const std::string message = format_guest(fmt, args);
    {
        std::lock_guard lock(error_mutex);
        ++bionic_error_message_count;
        if (bionic_error_one_per_line) {
            std::string location = std::string(filename ? filename : "") + ":" + std::to_string(line);
            if (location == last_location) {
                if (status != 0) std::exit(status);
                return;
            }
            last_location = std::move(location);
        }
    }
    if (bionic_error_print_progname) {
        bionic_error_print_progname();
    } else {
        print_prefix();
    }
    if (filename) std::fprintf(stderr, ": %s:%u", filename, line);
    if (!message.empty()) std::fprintf(stderr, ": %s", message.c_str());
    if (errnum != 0) std::fprintf(stderr, ": %s", bionic_strerror(errnum));
    std::fprintf(stderr, "\n");
    if (status != 0) std::exit(status);
}

// Guest variadic entries: build a SysV GuestArguments from registers, then
// tail-call the fixed-signature implementation (same pattern as
// format_entry.cpp). gp_offset counts fixed integer args before varargs.
__asm__(R"(
    .att_syntax
    .text
    .macro err_entry name, target, gp_offset, list_register
    .globl \name
    .p2align 4
    .seh_proc \name
\name:
    subq $248, %rsp
    .seh_stackalloc 248
    .seh_endprologue
    movq %rdi, 32(%rsp)
    movq %rsi, 40(%rsp)
    movq %rdx, 48(%rsp)
    movq %rcx, 56(%rsp)
    movq %r8, 64(%rsp)
    movq %r9, 72(%rsp)
    movaps %xmm0, 80(%rsp)
    movaps %xmm1, 96(%rsp)
    movaps %xmm2, 112(%rsp)
    movaps %xmm3, 128(%rsp)
    movaps %xmm4, 144(%rsp)
    movaps %xmm5, 160(%rsp)
    movaps %xmm6, 176(%rsp)
    movaps %xmm7, 192(%rsp)
    movl $\gp_offset, 208(%rsp)
    movl $48, 212(%rsp)
    leaq 256(%rsp), %rax
    movq %rax, 216(%rsp)
    leaq 32(%rsp), %rax
    movq %rax, 224(%rsp)
    leaq 208(%rsp), \list_register
    callq \target
    addq $248, %rsp
    retq
    .seh_endproc
    .endm

    err_entry bionic_warn, bionic_vwarn, 8, %rsi
    err_entry bionic_warnx, bionic_vwarnx, 8, %rsi
    err_entry bionic_err, bionic_verr, 16, %rdx
    err_entry bionic_errx, bionic_verrx, 16, %rdx
    err_entry bionic_error, bionic_error_impl, 24, %rcx
    err_entry bionic_error_at_line, bionic_error_at_line_impl, 40, %r8
    .intel_syntax noprefix
)");
