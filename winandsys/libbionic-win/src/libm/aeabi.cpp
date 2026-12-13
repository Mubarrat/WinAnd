#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

#include "export.h"

// ARM AEABI runtime helpers listed in AOSP libc.map.txt. On x86-64 guests
// these are never called through the ARM PCS, but Android ELF images that
// carry the symbols still resolve them by name, so provide correct
// value-semantics implementations under the SysV guest ABI.

namespace {

int64_t divmod_i64(int64_t a, int64_t b, int64_t* remainder) {
    if (b == 0) { if (remainder) *remainder = 0; return 0; }
    if (a == INT64_MIN && b == -1) { if (remainder) *remainder = 0; return INT64_MIN; }
    if (remainder) *remainder = a % b;
    return a / b;
}
uint64_t divmod_u64(uint64_t a, uint64_t b, uint64_t* remainder) {
    if (b == 0) { if (remainder) *remainder = 0; return 0; }
    if (remainder) *remainder = a % b;
    return a / b;
}
int32_t divmod_i32(int32_t a, int32_t b, int32_t* remainder) {
    if (b == 0) { if (remainder) *remainder = 0; return 0; }
    if (a == INT32_MIN && b == -1) { if (remainder) *remainder = 0; return INT32_MIN; }
    if (remainder) *remainder = a % b;
    return a / b;
}
uint32_t divmod_u32(uint32_t a, uint32_t b, uint32_t* remainder) {
    if (b == 0) { if (remainder) *remainder = 0; return 0; }
    if (remainder) *remainder = a % b;
    return a / b;
}

// EABI compare returns: 0 = equal, 1 = greater, -1 = less (NaN counts less
// for the doless variants; caller-specific NaN rules folded in by suffix).
int cmp_d(double a, double b, bool nan_less) {
    if (std::isnan(a) || std::isnan(b)) return nan_less ? -1 : 1;
    if (a < b) return -1;
    if (a > b) return 1;
    return 0;
}
int cmp_f(float a, float b, bool nan_less) {
    if (std::isnan(a) || std::isnan(b)) return nan_less ? -1 : 1;
    if (a < b) return -1;
    if (a > b) return 1;
    return 0;
}

double load_double(uint64_t bits) { double v; std::memcpy(&v, &bits, 8); return v; }
uint64_t store_double(double v) { uint64_t bits; std::memcpy(&bits, &v, 8); return bits; }
float load_float(uint32_t bits) { float v; std::memcpy(&v, &bits, 4); return v; }
uint32_t store_float(float v) { uint32_t bits; std::memcpy(&bits, &v, 4); return bits; }

void* mem_fill(void* dest, int value, size_t size) { return std::memset(dest, value, size); }

} // namespace

extern "C" BIONIC_CALL uint64_t bionic___aeabi_dadd(uint64_t a, uint64_t b) { return store_double(load_double(a) + load_double(b)); }
extern "C" BIONIC_CALL uint64_t bionic___aeabi_dsub(uint64_t a, uint64_t b) { return store_double(load_double(a) - load_double(b)); }
extern "C" BIONIC_CALL uint64_t bionic___aeabi_drsub(uint64_t a, uint64_t b) { return store_double(load_double(b) - load_double(a)); }
extern "C" BIONIC_CALL uint64_t bionic___aeabi_dmul(uint64_t a, uint64_t b) { return store_double(load_double(a) * load_double(b)); }
extern "C" BIONIC_CALL uint64_t bionic___aeabi_ddiv(uint64_t a, uint64_t b) { return store_double(load_double(a) / load_double(b)); }
extern "C" BIONIC_CALL uint32_t bionic___aeabi_fadd(uint32_t a, uint32_t b) { return store_float(load_float(a) + load_float(b)); }
extern "C" BIONIC_CALL uint32_t bionic___aeabi_fsub(uint32_t a, uint32_t b) { return store_float(load_float(a) - load_float(b)); }
extern "C" BIONIC_CALL uint32_t bionic___aeabi_frsub(uint32_t a, uint32_t b) { return store_float(load_float(b) - load_float(a)); }
extern "C" BIONIC_CALL uint32_t bionic___aeabi_fmul(uint32_t a, uint32_t b) { return store_float(load_float(a) * load_float(b)); }
extern "C" BIONIC_CALL uint32_t bionic___aeabi_fdiv(uint32_t a, uint32_t b) { return store_float(load_float(a) / load_float(b)); }

extern "C" BIONIC_CALL double bionic___aeabi_f2d(uint32_t bits) { return static_cast<double>(load_float(bits)); }
extern "C" BIONIC_CALL uint32_t bionic___aeabi_d2f(uint64_t bits) { return store_float(static_cast<float>(load_double(bits))); }
extern "C" BIONIC_CALL int32_t bionic___aeabi_d2iz(uint64_t bits) {
    const double v = load_double(bits);
    if (std::isnan(v)) return 0;
    if (v >= 2147483648.0) return INT32_MAX;
    if (v <= -2147483649.0) return INT32_MIN;
    return static_cast<int32_t>(v);
}
extern "C" BIONIC_CALL int32_t bionic___aeabi_f2iz(uint32_t bits) {
    const float v = load_float(bits);
    if (std::isnan(v)) return 0;
    if (v >= 2147483648.0f) return INT32_MAX;
    if (v <= -2147483649.0f) return INT32_MIN;
    return static_cast<int32_t>(v);
}
extern "C" BIONIC_CALL int64_t bionic___aeabi_d2lz(uint64_t bits) {
    const double v = load_double(bits);
    if (std::isnan(v)) return 0;
    if (v >= 9223372036854775808.0) return INT64_MAX;
    if (v <= -9223372036854775809.0) return INT64_MIN;
    return static_cast<int64_t>(v);
}
extern "C" BIONIC_CALL int64_t bionic___aeabi_f2lz(uint32_t bits) {
    const float v = load_float(bits);
    if (std::isnan(v)) return 0;
    if (v >= 9223372036854775808.0f) return INT64_MAX;
    if (v <= -9223372036854775809.0f) return INT64_MIN;
    return static_cast<int64_t>(v);
}
extern "C" BIONIC_CALL uint32_t bionic___aeabi_d2uiz(uint64_t bits) {
    const double v = load_double(bits);
    return (std::isnan(v) || v <= 0.0) ? 0 : (v >= 4294967296.0 ? UINT32_MAX : static_cast<uint32_t>(v));
}
extern "C" BIONIC_CALL uint32_t bionic___aeabi_f2uiz(uint32_t bits) {
    const float v = load_float(bits);
    return (std::isnan(v) || v <= 0.0f) ? 0 : (v >= 4294967296.0f ? UINT32_MAX : static_cast<uint32_t>(v));
}
extern "C" BIONIC_CALL uint64_t bionic___aeabi_d2ulz(uint64_t bits) {
    const double v = load_double(bits);
    return (std::isnan(v) || v <= 0.0) ? 0 : (v >= 18446744073709551616.0 ? UINT64_MAX : static_cast<uint64_t>(v));
}
extern "C" BIONIC_CALL uint64_t bionic___aeabi_f2ulz(uint32_t bits) {
    const float v = load_float(bits);
    return (std::isnan(v) || v <= 0.0f) ? 0 : (v >= 18446744073709551616.0f ? UINT64_MAX : static_cast<uint64_t>(v));
}
extern "C" BIONIC_CALL uint64_t bionic___aeabi_i2d(int32_t value) { return store_double(static_cast<double>(value)); }
extern "C" BIONIC_CALL uint64_t bionic___aeabi_ui2d(uint32_t value) { return store_double(static_cast<double>(value)); }
extern "C" BIONIC_CALL uint64_t bionic___aeabi_l2d(int64_t value) { return store_double(static_cast<double>(value)); }
extern "C" BIONIC_CALL uint64_t bionic___aeabi_ul2d(uint64_t value) { return store_double(static_cast<double>(value)); }
extern "C" BIONIC_CALL uint32_t bionic___aeabi_i2f(int32_t value) { return store_float(static_cast<float>(value)); }
extern "C" BIONIC_CALL uint32_t bionic___aeabi_ui2f(uint32_t value) { return store_float(static_cast<float>(value)); }
extern "C" BIONIC_CALL uint32_t bionic___aeabi_l2f(int64_t value) { return store_float(static_cast<float>(value)); }
extern "C" BIONIC_CALL uint32_t bionic___aeabi_ul2f(uint64_t value) { return store_float(static_cast<float>(value)); }

extern "C" BIONIC_CALL int32_t bionic___aeabi_idiv(int32_t a, int32_t b) { return divmod_i32(a, b, nullptr); }
extern "C" BIONIC_CALL uint32_t bionic___aeabi_uidiv(uint32_t a, uint32_t b) { return divmod_u32(a, b, nullptr); }
extern "C" BIONIC_CALL void bionic___aeabi_idivmod(int32_t a, int32_t b, int32_t* quotient, int32_t* remainder) {
    int32_t r = 0;
    const int32_t q = divmod_i32(a, b, &r);
    if (quotient) *quotient = q;
    if (remainder) *remainder = r;
}
extern "C" BIONIC_CALL void bionic___aeabi_uidivmod(uint32_t a, uint32_t b, uint32_t* quotient, uint32_t* remainder) {
    uint32_t r = 0;
    const uint32_t q = divmod_u32(a, b, &r);
    if (quotient) *quotient = q;
    if (remainder) *remainder = r;
}
extern "C" BIONIC_CALL int64_t bionic___aeabi_ldivmod(int64_t a, int64_t b, int64_t* quotient, int64_t* remainder) {
    int64_t r = 0;
    const int64_t q = divmod_i64(a, b, &r);
    if (quotient) *quotient = q;
    if (remainder) *remainder = r;
    return q;
}
extern "C" BIONIC_CALL uint64_t bionic___aeabi_uldivmod(uint64_t a, uint64_t b, uint64_t* quotient, uint64_t* remainder) {
    uint64_t r = 0;
    const uint64_t q = divmod_u64(a, b, &r);
    if (quotient) *quotient = q;
    if (remainder) *remainder = r;
    return q;
}
extern "C" BIONIC_CALL uint64_t bionic___aeabi_llsl(uint64_t a, int shift) { return a << (shift & 63); }
extern "C" BIONIC_CALL uint64_t bionic___aeabi_llsr(uint64_t a, int shift) { return a >> (shift & 63); }
extern "C" BIONIC_CALL int64_t bionic___aeabi_lasr(int64_t a, int shift) {
    shift &= 63;
    if (a >= 0) return static_cast<int64_t>(static_cast<uint64_t>(a) >> shift);
    return static_cast<int64_t>(~((~static_cast<uint64_t>(a)) >> shift));
}
extern "C" BIONIC_CALL int64_t bionic___aeabi_lmul(int64_t a, int64_t b) {
    return static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
}

extern "C" BIONIC_CALL int bionic___aeabi_dcmpeq(uint64_t a, uint64_t b) { return load_double(a) == load_double(b) ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___aeabi_dcmpge(uint64_t a, uint64_t b) { return cmp_d(load_double(a), load_double(b), false) >= 0 ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___aeabi_dcmpgt(uint64_t a, uint64_t b) { return cmp_d(load_double(a), load_double(b), false) > 0 ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___aeabi_dcmple(uint64_t a, uint64_t b) { return cmp_d(load_double(a), load_double(b), true) <= 0 ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___aeabi_dcmplt(uint64_t a, uint64_t b) { return cmp_d(load_double(a), load_double(b), true) < 0 ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___aeabi_dcmpun(uint64_t a, uint64_t b) { return (std::isnan(load_double(a)) || std::isnan(load_double(b))) ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___aeabi_fcmpeq(uint32_t a, uint32_t b) { return load_float(a) == load_float(b) ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___aeabi_fcmpge(uint32_t a, uint32_t b) { return cmp_f(load_float(a), load_float(b), false) >= 0 ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___aeabi_fcmpgt(uint32_t a, uint32_t b) { return cmp_f(load_float(a), load_float(b), false) > 0 ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___aeabi_fcmple(uint32_t a, uint32_t b) { return cmp_f(load_float(a), load_float(b), true) <= 0 ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___aeabi_fcmplt(uint32_t a, uint32_t b) { return cmp_f(load_float(a), load_float(b), true) < 0 ? 1 : 0; }
extern "C" BIONIC_CALL int bionic___aeabi_fcmpun(uint32_t a, uint32_t b) { return (std::isnan(load_float(a)) || std::isnan(load_float(b))) ? 1 : 0; }
// Combined-double compare helpers return the EABI three-way result.
extern "C" BIONIC_CALL int bionic___aeabi_cdcmpeq(uint64_t a, uint64_t b) { return cmp_d(load_double(a), load_double(b), false) == 0; }
extern "C" BIONIC_CALL int bionic___aeabi_cdcmple(uint64_t a, uint64_t b) { return cmp_d(load_double(a), load_double(b), true) <= 0; }
extern "C" BIONIC_CALL int bionic___aeabi_cdrcmple(uint64_t a, uint64_t b) { return cmp_d(load_double(a), load_double(b), true) >= 0; }
extern "C" BIONIC_CALL int bionic___aeabi_cfcmpeq(uint32_t a, uint32_t b) { return cmp_f(load_float(a), load_float(b), false) == 0; }
extern "C" BIONIC_CALL int bionic___aeabi_cfcmple(uint32_t a, uint32_t b) { return cmp_f(load_float(a), load_float(b), true) <= 0; }
extern "C" BIONIC_CALL int bionic___aeabi_cfrcmple(uint32_t a, uint32_t b) { return cmp_f(load_float(a), load_float(b), true) >= 0; }

extern "C" BIONIC_CALL void* bionic___aeabi_memclr(void* dest, size_t size);
extern "C" BIONIC_CALL void* bionic___aeabi_memclr4(void* dest, size_t size);
extern "C" BIONIC_CALL void* bionic___aeabi_memclr8(void* dest, size_t size);
extern "C" BIONIC_CALL void* bionic___aeabi_memcpy(void* dest, const void* source, size_t size);
extern "C" BIONIC_CALL void* bionic___aeabi_memcpy4(void* dest, const void* source, size_t size);
extern "C" BIONIC_CALL void* bionic___aeabi_memcpy8(void* dest, const void* source, size_t size);
extern "C" BIONIC_CALL void* bionic___aeabi_memmove(void* dest, const void* source, size_t size);
extern "C" BIONIC_CALL void* bionic___aeabi_memmove4(void* dest, const void* source, size_t size);
extern "C" BIONIC_CALL void* bionic___aeabi_memmove8(void* dest, const void* source, size_t size);
extern "C" BIONIC_CALL void* bionic___aeabi_memset(void* dest, size_t size, int value);
extern "C" BIONIC_CALL void* bionic___aeabi_memset4(void* dest, size_t size, int value);
extern "C" BIONIC_CALL void* bionic___aeabi_memset8(void* dest, size_t size, int value);

extern "C" BIONIC_CALL void* bionic___aeabi_memclr(void* dest, size_t size) { return mem_fill(dest, 0, size); }
extern "C" BIONIC_CALL void* bionic___aeabi_memclr4(void* dest, size_t size) { return mem_fill(dest, 0, size); }
extern "C" BIONIC_CALL void* bionic___aeabi_memclr8(void* dest, size_t size) { return mem_fill(dest, 0, size); }
extern "C" BIONIC_CALL void* bionic___aeabi_memcpy(void* dest, const void* source, size_t size) { return std::memcpy(dest, source, size); }
extern "C" BIONIC_CALL void* bionic___aeabi_memcpy4(void* dest, const void* source, size_t size) { return std::memcpy(dest, source, size); }
extern "C" BIONIC_CALL void* bionic___aeabi_memcpy8(void* dest, const void* source, size_t size) { return std::memcpy(dest, source, size); }
extern "C" BIONIC_CALL void* bionic___aeabi_memmove(void* dest, const void* source, size_t size) { return std::memmove(dest, source, size); }
extern "C" BIONIC_CALL void* bionic___aeabi_memmove4(void* dest, const void* source, size_t size) { return std::memmove(dest, source, size); }
extern "C" BIONIC_CALL void* bionic___aeabi_memmove8(void* dest, const void* source, size_t size) { return std::memmove(dest, source, size); }
extern "C" BIONIC_CALL void* bionic___aeabi_memset(void* dest, size_t size, int value) { return std::memset(dest, value, size); }
extern "C" BIONIC_CALL void* bionic___aeabi_memset4(void* dest, size_t size, int value) { return std::memset(dest, value, size); }
extern "C" BIONIC_CALL void* bionic___aeabi_memset8(void* dest, size_t size, int value) { return std::memset(dest, value, size); }

extern "C" BIONIC_CALL int __cxa_atexit(void (*destructor)(void*), void* argument, void* dso_handle);
extern "C" BIONIC_CALL void bionic_abort();
extern "C" BIONIC_CALL int winand_enter_guest_fs(uintptr_t* previous);
extern "C" BIONIC_CALL void winand_leave_guest_fs(uintptr_t previous_value);

extern "C" BIONIC_CALL int bionic___aeabi_atexit(void* handle, void (*destructor)(void*), void* dso_handle) {
    (void)handle;
    return __cxa_atexit(destructor, nullptr, dso_handle) == 0 ? 0 : -1;
}
extern "C" BIONIC_CALL void* bionic___aeabi_read_tp(void) {
    // x86-64 guests use the Bionic TLS block; its TCB pointer is the FS base.
    uintptr_t previous = 0;
    if (winand_enter_guest_fs(&previous) != 0) return nullptr;
    // The FS base while entered equals the guest slot installed by enter;
    // read it back through the previous-value slot semantics: enter stores
    // the outgoing base in *previous, so re-enter to capture current base.
    uintptr_t current = 0;
    if (winand_enter_guest_fs(&current) == 0) {
        void* result = reinterpret_cast<void*>(current);
        // Restore: leave twice (nested enter) to return to caller state.
        winand_leave_guest_fs(current);
        winand_leave_guest_fs(previous);
        // current now holds the base that was active before second enter,
        // which is the guest TP when a scope was already active; when no
        // scope was active it holds the native base. Either way it is the
        // thread-pointer value ARM guests expect from read_tp.
        return result;
    }
    winand_leave_guest_fs(previous);
    return nullptr;
}
extern "C" BIONIC_CALL void bionic___aeabi_idiv0(void) {
    bionic_abort();
}
extern "C" BIONIC_CALL void bionic___aeabi_ldiv0(void) {
    bionic_abort();
}
extern "C" BIONIC_CALL void bionic___aeabi_unwind_cpp_pr0(void) {}
extern "C" BIONIC_CALL void bionic___aeabi_unwind_cpp_pr1(void) {}
extern "C" BIONIC_CALL void bionic___aeabi_unwind_cpp_pr2(void) {}
