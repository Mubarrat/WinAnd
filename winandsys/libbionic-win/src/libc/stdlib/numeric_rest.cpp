#include "libc/errno.h"
#include "libc/math.h"
#include "libc/search.h"
#include "libc/stdlib.h"

#include <Windows.h>

#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>
#include <string>

extern "C" BIONIC_CALL int bionic_ffs(int value) {
    const uint32_t bits = static_cast<uint32_t>(value);
    return bits ? std::countr_zero(bits) + 1 : 0;
}
extern "C" BIONIC_CALL int bionic_ffsl(long value) {
    const unsigned long bits = static_cast<unsigned long>(value);
    return bits ? std::countr_zero(bits) + 1 : 0;
}
extern "C" BIONIC_CALL int bionic_ffsll(long long value) {
    const unsigned long long bits = static_cast<unsigned long long>(value);
    return bits ? std::countr_zero(bits) + 1 : 0;
}

struct BionicLdiv {
    int64_t quot;
    int64_t rem;
};
extern "C" BIONIC_CALL BionicLdiv bionic_ldiv(int64_t numerator, int64_t denominator) {
    if (denominator == 0) { errno = 8; return {0, 0}; }
    if (numerator == INT64_MIN && denominator == -1) return {INT64_MIN, 0};
    return {numerator / denominator, numerator % denominator};
}
extern "C" BIONIC_CALL BionicLdiv bionic_lldiv(int64_t numerator, int64_t denominator) {
    return bionic_ldiv(numerator, denominator);
}
extern "C" BIONIC_CALL BionicLdiv bionic_imaxdiv(int64_t numerator, int64_t denominator) {
    return bionic_ldiv(numerator, denominator);
}

extern "C" BIONIC_CALL double bionic_casinh(double re, double im) {
    (void)re; (void)im;
    errno = 38;
    return std::numeric_limits<double>::quiet_NaN();
}
extern "C" BIONIC_CALL float bionic_casinhf(float re, float im) {
    (void)re; (void)im;
    errno = 38;
    return std::numeric_limits<float>::quiet_NaN();
}

// bionic_lround is defined in libm/math.cpp (MATH_LONG_UNARY).
extern "C" BIONIC_CALL float bionic_scalbf(float value, float exponent) {
    return std::ldexp(value, static_cast<int>(exponent));
}

extern "C" BIONIC_CALL double bionic_gamma_r(double value, int* sign) {
    const double result = std::lgamma(value);
    if (sign) *sign = result >= 0.0 ? 1 : -1;
    const double magnitude = std::exp(result);
    return result >= 0.0 ? magnitude : -magnitude;
}
extern "C" BIONIC_CALL float bionic_gammaf_r(float value, int* sign) {
    const float result = std::lgamma(value);
    if (sign) *sign = result >= 0.0f ? 1 : -1;
    const float magnitude = std::exp(result);
    return result >= 0.0f ? magnitude : -magnitude;
}
extern "C" BIONIC_CALL double bionic_lgamma_r(double value, int* sign) {
    const double result = std::lgamma(value);
    if (sign) *sign = result >= 0.0 ? 1 : -1;
    return result;
}
extern "C" BIONIC_CALL float bionic_lgammaf_r(float value, int* sign) {
    const float result = std::lgamma(value);
    if (sign) *sign = result >= 0.0f ? 1 : -1;
    return result;
}

extern "C" BIONIC_CALL void bionic_memswap(void* a, void* b, size_t size) {
    if (!a || !b || a == b) return;
    auto* left = static_cast<unsigned char*>(a);
    auto* right = static_cast<unsigned char*>(b);
    for (size_t i = 0; i < size; ++i) {
        const unsigned char temp = left[i];
        left[i] = right[i];
        right[i] = temp;
    }
}

extern "C" BIONIC_CALL unsigned long bionic_get_avphys_pages(void) {
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (!GlobalMemoryStatusEx(&memory)) return 0;
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return static_cast<unsigned long>(memory.ullAvailPhys / info.dwPageSize);
}
extern "C" BIONIC_CALL unsigned long bionic_get_phys_pages(void) {
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (!GlobalMemoryStatusEx(&memory)) return 0;
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return static_cast<unsigned long>(memory.ullTotalPhys / info.dwPageSize);
}
extern "C" BIONIC_CALL int bionic_getdtablesize(void) {
    return 1024;
}
extern "C" BIONIC_CALL int bionic_issetugid(void) {
    return 0;
}
extern "C" BIONIC_CALL int bionic_bindresvport(int fd, void* address) {
    (void)fd; (void)address;
    errno = 38;
    return -1;
}

extern "C" BIONIC_CALL int bionic_get_malloc_leak_info(void* callbacks) {
    (void)callbacks;
    return 0;
}
extern "C" BIONIC_CALL void bionic_free_malloc_leak_info(void* info) {
    (void)info;
}
extern "C" BIONIC_CALL void bionic_free_sized(void* pointer, size_t size) {
    (void)size;
    bionic_free(pointer);
}
extern "C" BIONIC_CALL void bionic_free_aligned_sized(void* pointer, size_t alignment, size_t size) {
    (void)alignment; (void)size;
    bionic_free(pointer);
}
