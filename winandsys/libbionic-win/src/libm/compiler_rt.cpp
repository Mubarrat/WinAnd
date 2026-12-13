#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

#include "export.h"

// Compiler-rt arithmetic entry points exported for guest link compatibility.
// x86-64 guests normally inline these, but AOSP libc.map.txt lists them, so
// WinAnd provides correct host-ABI implementations. All use the SysV guest
// ABI (BIONIC_CALL) like the rest of libm.

namespace {

int compare_double(double a, double b) {
    if (std::isnan(a) || std::isnan(b)) return 1; // unordered > others (compiler-rt convention: 1)
    if (a < b) return -1;
    if (a > b) return 1;
    return 0;
}
int compare_float(float a, float b) {
    if (std::isnan(a) || std::isnan(b)) return 1;
    if (a < b) return -1;
    if (a > b) return 1;
    return 0;
}

int64_t clamp_to_int64(double value) {
    if (std::isnan(value)) return 0;
    if (value >= 9223372036854775808.0) return INT64_MAX;
    if (value <= -9223372036854775809.0) return INT64_MIN;
    return static_cast<int64_t>(value);
}
uint64_t clamp_to_uint64(double value) {
    if (std::isnan(value) || value <= 0.0) return 0;
    if (value >= 18446744073709551616.0) return UINT64_MAX;
    return static_cast<uint64_t>(value);
}
int32_t clamp_to_int32(double value) {
    if (std::isnan(value)) return 0;
    if (value >= 2147483648.0) return INT32_MAX;
    if (value <= -2147483649.0) return INT32_MIN;
    return static_cast<int32_t>(value);
}
uint32_t clamp_to_uint32(double value) {
    if (std::isnan(value) || value <= 0.0) return 0;
    if (value >= 4294967296.0) return UINT32_MAX;
    return static_cast<uint32_t>(value);
}

int64_t divmod_int64(int64_t a, int64_t b, int64_t* remainder) {
    if (b == 0) return 0;
    if (a == INT64_MIN && b == -1) { if (remainder) *remainder = 0; return INT64_MIN; }
    if (remainder) *remainder = a % b;
    return a / b;
}
uint64_t divmod_uint64(uint64_t a, uint64_t b, uint64_t* remainder) {
    if (b == 0) return 0;
    if (remainder) *remainder = a % b;
    return a / b;
}

} // namespace

extern "C" BIONIC_CALL double bionic___adddf3(double a, double b) { return a + b; }
extern "C" BIONIC_CALL double bionic___subdf3(double a, double b) { return a - b; }
extern "C" BIONIC_CALL double bionic___muldf3(double a, double b) { return a * b; }
extern "C" BIONIC_CALL double bionic___divdf3(double a, double b) { return a / b; }
extern "C" BIONIC_CALL float bionic___addsf3(float a, float b) { return a + b; }
extern "C" BIONIC_CALL float bionic___subsf3(float a, float b) { return a - b; }
extern "C" BIONIC_CALL float bionic___mulsf3(float a, float b) { return a * b; }
extern "C" BIONIC_CALL float bionic___divsf3(float a, float b) { return a / b; }

extern "C" BIONIC_CALL int64_t bionic___muldi3(int64_t a, int64_t b) {
    return static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
}
extern "C" BIONIC_CALL int64_t bionic___divdi3(int64_t a, int64_t b) { return divmod_int64(a, b, nullptr); }
extern "C" BIONIC_CALL int64_t bionic___moddi3(int64_t a, int64_t b) { int64_t r = 0; divmod_int64(a, b, &r); return r; }
extern "C" BIONIC_CALL uint64_t bionic___udivdi3(uint64_t a, uint64_t b) { return divmod_uint64(a, b, nullptr); }
extern "C" BIONIC_CALL uint64_t bionic___umoddi3(uint64_t a, uint64_t b) { uint64_t r = 0; divmod_uint64(a, b, &r); return r; }
extern "C" BIONIC_CALL int32_t bionic___divsi3(int32_t a, int32_t b) {
    if (b == 0) return 0;
    if (a == INT32_MIN && b == -1) return INT32_MIN;
    return a / b;
}
extern "C" BIONIC_CALL uint32_t bionic___udivsi3(uint32_t a, uint32_t b) { return b ? a / b : 0; }

extern "C" BIONIC_CALL int64_t bionic___ashldi3(int64_t a, int shift) {
    shift &= 63;
    return static_cast<int64_t>(static_cast<uint64_t>(a) << shift);
}
extern "C" BIONIC_CALL int64_t bionic___ashrdi3(int64_t a, int shift) {
    shift &= 63;
    if (a >= 0) return static_cast<int64_t>(static_cast<uint64_t>(a) >> shift);
    return static_cast<int64_t>(~((~static_cast<uint64_t>(a)) >> shift));
}
extern "C" BIONIC_CALL uint64_t bionic___lshrdi3(uint64_t a, int shift) {
    shift &= 63;
    return a >> shift;
}

extern "C" BIONIC_CALL int bionic___cmpdf2(double a, double b) { return compare_double(a, b); }
extern "C" BIONIC_CALL int bionic___cmpsf2(float a, float b) { return compare_float(a, b); }
extern "C" BIONIC_CALL int bionic___eqdf2(double a, double b) { return a == b ? 0 : 1; }
extern "C" BIONIC_CALL int bionic___nedf2(double a, double b) { return a != b ? 0 : 1; }
extern "C" BIONIC_CALL int bionic___gtdf2(double a, double b) { return a > b ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___gedf2(double a, double b) { return a >= b ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___ltdf2(double a, double b) { return a < b ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___ledf2(double a, double b) { return a <= b ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___unorddf2(double a, double b) { return (std::isnan(a) || std::isnan(b)) ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___eqsf2(float a, float b) { return a == b ? 0 : 1; }
extern "C" BIONIC_CALL int bionic___nesf2(float a, float b) { return a != b ? 0 : 1; }
extern "C" BIONIC_CALL int bionic___gtsf2(float a, float b) { return a > b ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___gesf2(float a, float b) { return a >= b ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___ltsf2(float a, float b) { return a < b ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___lesf2(float a, float b) { return a <= b ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___unordsf2(float a, float b) { return (std::isnan(a) || std::isnan(b)) ? 1 : 0; }

extern "C" BIONIC_CALL double bionic___extendsfdf2(float value) { return static_cast<double>(value); }
extern "C" BIONIC_CALL float bionic___truncdfsf2(double value) { return static_cast<float>(value); }

extern "C" BIONIC_CALL int64_t bionic___fixdfdi(double value) { return clamp_to_int64(value); }
extern "C" BIONIC_CALL int32_t bionic___fixdfsi(double value) { return clamp_to_int32(value); }
extern "C" BIONIC_CALL int64_t bionic___fixsfdi(float value) { return clamp_to_int64(value); }
extern "C" BIONIC_CALL int32_t bionic___fixsfsi(float value) { return clamp_to_int32(value); }
extern "C" BIONIC_CALL uint64_t bionic___fixunsdfdi(double value) { return clamp_to_uint64(value); }
extern "C" BIONIC_CALL uint32_t bionic___fixunsdfsi(double value) { return clamp_to_uint32(value); }
extern "C" BIONIC_CALL uint64_t bionic___fixunssfdi(float value) { return clamp_to_uint64(value); }
extern "C" BIONIC_CALL uint32_t bionic___fixunssfsi(float value) { return clamp_to_uint32(value); }

extern "C" BIONIC_CALL double bionic___floatdidf(int64_t value) { return static_cast<double>(value); }
extern "C" BIONIC_CALL float bionic___floatdisf(int64_t value) { return static_cast<float>(value); }
extern "C" BIONIC_CALL double bionic___floatsidf(int32_t value) { return static_cast<double>(value); }
extern "C" BIONIC_CALL float bionic___floatsisf(int32_t value) { return static_cast<float>(value); }
extern "C" BIONIC_CALL double bionic___floatundidf(uint64_t value) { return static_cast<double>(value); }
extern "C" BIONIC_CALL float bionic___floatundisf(uint64_t value) { return static_cast<float>(value); }
extern "C" BIONIC_CALL double bionic___floatunsidf(uint32_t value) { return static_cast<double>(value); }
extern "C" BIONIC_CALL float bionic___floatunsisf(uint32_t value) { return static_cast<float>(value); }

extern "C" BIONIC_CALL int bionic___popcountsi2(uint32_t value) { return std::popcount(value); }
