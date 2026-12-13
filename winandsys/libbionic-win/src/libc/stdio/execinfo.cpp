#include "libc/execinfo.h"

#include <Windows.h>
#include <imagehlp.h>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "libc/malloc.h"
#include "libc/unistd.h"
#include "libc/errno.h"

#pragma comment(lib, "dbghelp.lib")

int bionic_backtrace(void** buffer, int size) {
    if (!buffer || size <= 0) { errno = 22; return -1; }
    const unsigned short frames = CaptureStackBackTrace(1, static_cast<DWORD>((std::min)(size, 64)), buffer, nullptr);
    return static_cast<int>(frames);
}

char** bionic_backtrace_symbols(void* const* buffer, int size) {
    if (!buffer || size < 0) { errno = 22; return nullptr; }
    auto** result = static_cast<char**>(bionic_malloc(sizeof(char*) * static_cast<size_t>(size > 0 ? size : 1)));
    if (!result) return nullptr;
    SYMBOL_INFO* symbol = static_cast<SYMBOL_INFO*>(bionic_malloc(sizeof(SYMBOL_INFO) + 256));
    if (!symbol) { bionic_free(result); return nullptr; }
    symbol->MaxNameLen = 255;
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    HANDLE process = GetCurrentProcess();
    SymInitialize(process, nullptr, TRUE);
    for (int i = 0; i < size; ++i) {
        DWORD64 displacement = 0;
        const DWORD64 address = reinterpret_cast<DWORD64>(buffer[i]);
        const bool found = SymFromAddr(process, address, &displacement, symbol);
        char line[512];
        if (found && symbol->Name[0]) {
            std::snprintf(line, sizeof(line), "%s+0x%llx [0x%p]", symbol->Name,
                          static_cast<unsigned long long>(displacement), buffer[i]);
        } else {
            std::snprintf(line, sizeof(line), "[0x%p]", buffer[i]);
        }
        const size_t length = std::strlen(line) + 1;
        result[i] = static_cast<char*>(bionic_malloc(length));
        if (result[i]) std::memcpy(result[i], line, length);
    }
    bionic_free(symbol);
    return result;
}

void bionic_backtrace_symbols_fd(void* const* buffer, int size, int fd) {
    char** symbols = bionic_backtrace_symbols(buffer, size);
    if (!symbols) return;
    for (int i = 0; i < size; ++i) {
        if (!symbols[i]) continue;
        const size_t length = std::strlen(symbols[i]);
        write(fd, symbols[i], length);
        write(fd, "\n", 1);
        bionic_free(symbols[i]);
    }
    bionic_free(symbols);
}
