#include "libc/fenv.h"

#include <cfenv>
#include <cstdint>
#include <algorithm>
#include <cstring>

namespace {

// Guest (AOSP x86-64) bits differ from the MSVC host bits, so translate:
//   guest INVALID=0x01 DIVBYZERO=0x04 OVERFLOW=0x08 UNDERFLOW=0x10 INEXACT=0x20
//   host  INVALID=16   DIVBYZERO=8  OVERFLOW=4  UNDERFLOW=2  INEXACT=1
//   guest rounding TONEAREST=0 DOWNWARD=0x400 UPWARD=0x800 TOWARDZERO=0xc00
//   host  rounding TONEAREST=0 DOWNWARD=0x100 UPWARD=0x200 TOWARDZERO=0x300
int to_host_excepts(int excepts) {
    int host = 0;
    if (excepts & BIONIC_FE_INVALID) host |= 16;
    if (excepts & BIONIC_FE_DIVBYZERO) host |= 8;
    if (excepts & BIONIC_FE_OVERFLOW) host |= 4;
    if (excepts & BIONIC_FE_UNDERFLOW) host |= 2;
    if (excepts & BIONIC_FE_INEXACT) host |= 1;
    return host;
}

int from_host_excepts(int excepts) {
    int guest = 0;
    if (excepts & 16) guest |= BIONIC_FE_INVALID;
    if (excepts & 8) guest |= BIONIC_FE_DIVBYZERO;
    if (excepts & 4) guest |= BIONIC_FE_OVERFLOW;
    if (excepts & 2) guest |= BIONIC_FE_UNDERFLOW;
    if (excepts & 1) guest |= BIONIC_FE_INEXACT;
    return guest;
}

int to_host_rounding(int rounding) {
    switch (rounding) {
    case BIONIC_FE_DOWNWARD: return 0x100;
    case BIONIC_FE_UPWARD: return 0x200;
    case BIONIC_FE_TOWARDZERO: return 0x300;
    default: return 0;
    }
}

int from_host_rounding(int rounding) {
    switch (rounding) {
    case 0x100: return BIONIC_FE_DOWNWARD;
    case 0x200: return BIONIC_FE_UPWARD;
    case 0x300: return BIONIC_FE_TOWARDZERO;
    default: return BIONIC_FE_TONEAREST;
    }
}

} // namespace

int bionic_feclearexcept(int excepts) {
    std::feclearexcept(to_host_excepts(excepts));
    return 0;
}

int bionic_fegetexceptflag(bionic_fexcept_t* flag, int excepts) {
    if (!flag) return -1;
    std::memset(flag->__env, 0, sizeof(flag->__env));
    flag->__env[0] = static_cast<uint32_t>(from_host_excepts(std::fetestexcept(to_host_excepts(excepts))));
    return 0;
}

int bionic_fesetexceptflag(const bionic_fexcept_t* flag, int excepts) {
    if (!flag) return -1;
    const int wanted_guest = excepts & BIONIC_FE_ALL_EXCEPT;
    std::feclearexcept(to_host_excepts(wanted_guest));
    const int raise_guest = static_cast<int>(flag->__env[0]) & wanted_guest;
    if (raise_guest) std::feraiseexcept(to_host_excepts(raise_guest));
    return 0;
}

int bionic_feraiseexcept(int excepts) {
    std::feraiseexcept(to_host_excepts(excepts));
    return 0;
}

int bionic_fetestexcept(int excepts) {
    return from_host_excepts(std::fetestexcept(to_host_excepts(excepts)));
}

int bionic_fegetround() {
    return from_host_rounding(std::fegetround());
}

int bionic_fesetround(int rounding) {
    return std::fesetround(to_host_rounding(rounding));
}

int bionic_fegetenv(bionic_fenv_t* env) {
    if (!env) return -1;
    std::memset(env->__env, 0, sizeof(env->__env));
    env->__env[0] = static_cast<uint32_t>(from_host_excepts(std::fetestexcept(FE_ALL_EXCEPT)));
    env->__env[1] = static_cast<uint32_t>(from_host_rounding(std::fegetround()));
    return 0;
}

int bionic_fesetenv(const bionic_fenv_t* env) {
    if (!env) return -1;
    std::fesetround(to_host_rounding(static_cast<int>(env->__env[1])));
    std::feclearexcept(FE_ALL_EXCEPT);
    const int guest = static_cast<int>(env->__env[0]) & BIONIC_FE_ALL_EXCEPT;
    if (guest) std::feraiseexcept(to_host_excepts(guest));
    return 0;
}

int bionic_feholdexcept(bionic_fenv_t* env) {
    if (!env) return -1;
    std::memset(env->__env, 0, sizeof(env->__env));
    env->__env[0] = static_cast<uint32_t>(from_host_excepts(std::fetestexcept(FE_ALL_EXCEPT)));
    env->__env[1] = static_cast<uint32_t>(from_host_rounding(std::fegetround()));
    std::feclearexcept(FE_ALL_EXCEPT);
    return 0;
}

int bionic_feupdateenv(const bionic_fenv_t* env) {
    const int raised_host = std::fetestexcept(FE_ALL_EXCEPT);
    bionic_fesetenv(env);
    if (raised_host) std::feraiseexcept(raised_host);
    return 0;
}

int bionic_feenableexcept(int) { return -1; }
int bionic_fedisableexcept(int) { return -1; }
int bionic_fegetexcept() { return 0; }
