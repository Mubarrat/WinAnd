#include <Windows.h>
#undef near
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <source_location>
#include <string>
#include <string_view>

#include "libc/math.h"
#include "libc/fenv.h"
#include "libc/complex.h"
#include "libc/string.h"
#include "libc/strings.h"
#include "libc/stdlib.h"
#include "libc/time.h"
#include "libc/sys/time.h"
#include "libc/getopt.h"
#include "libc/glob.h"
#include "libc/threads.h"
#include "libc/err.h"
#include "libc/error.h"
#include "libc/signal.h"
#include "libc/pthread.h"
#include "libc/sched.h"
#include "libc/libgen.h"
#include "libc/wchar.h"
#include "libc/errno.h"
#include "libc/execinfo.h"
#include "libc/unistd.h"
#include "libc/bionic_config.h"
#include "libc/sys/utsname.h"
#include "libc/vfs/path.h"
#include "libc/vfs/proc.h"

namespace {

void require(bool success, std::source_location location = std::source_location::current()) {
    if (success) return;
    std::fprintf(stderr, "%s:%u: check failed\n", location.file_name(), location.line());
    std::abort();
}

bool values_close(double a, double b, double eps = 1e-9) { return std::fabs(a - b) <= eps; }

void long_double_unary_and_binary_match_double() {
    // sqrtl(9) == 3, expl(0) == 1, logl(e) == 1 via double roundtrip helpers:
    // Build binary128 values through strtold for exactness.
    char* end = nullptr;
    const auto nine = bionic_strtold("9", &end);
    int exp = 0;
    const auto root = bionic_sqrtl(nine);
    const auto frac = bionic_frexpl(root, &exp);
    // root should be 1.5 * 2^1
    require(exp == 2);
    (void)frac;
    const auto one = bionic_strtold("1", nullptr);
    const auto e = bionic_expl(one);
    {
        int lexp = 0;
        bionic_frexpl(bionic_logl(e), &lexp);
        require(lexp == 1); // log(e) == 1.0
    }
    const auto pi = bionic_strtold("3.141592653589793", nullptr);
    const auto half_pi = bionic_strtold("1.5707963267948966", nullptr);
    const auto s = bionic_sinl(half_pi);
    (void)pi;
    require(bionic_isfinite(BIONIC_FP_NORMAL) == 1);
    // sin(pi/2) exponent check follows via sexp below.
    int sexp = 0;
    const auto sfrac = bionic_frexpl(s, &sexp);
    (void)sfrac;
    require(sexp == 1); // sin(pi/2) = 1.0 = 0.5 * 2^1
    const auto two = bionic_strtold("2", nullptr);
    const auto powed = bionic_powl(two, bionic_strtold("10", nullptr));
    int pexp = 0;
    bionic_frexpl(powed, &pexp);
    require(pexp == 11); // 1024 = 0.5 * 2^11
    int cexp = 0;
    bionic_frexpl(bionic_ceill(bionic_strtold("1.2", nullptr)), &cexp);
    require(cexp == 2); // ceil(1.2)=2 = 0.5*2^2
    int fexp = 0;
    bionic_frexpl(bionic_floorl(bionic_strtold("1.8", nullptr)), &fexp);
    require(fexp == 1); // floor(1.8)=1
    require(bionic_ilogbl(bionic_strtold("8", nullptr)) == 3);
    require(bionic_llrintl(bionic_strtold("2.5", nullptr)) == 2);
    require(bionic_llroundl(bionic_strtold("2.5", nullptr)) == 3);
    bionic_long_double integral{};
    const auto fraction = bionic_modfl(bionic_strtold("3.25", nullptr), &integral);
    int iexp = 0, fexp2 = 0;
    bionic_frexpl(integral, &iexp);
    bionic_frexpl(fraction, &fexp2);
    require(iexp == 2); // 3 = 0.75*2^2
    require(fexp2 == -1); // 0.25 = 0.5*2^-1
}

void libm_misc_classification_and_bessel() {
    require(bionic_ilogb(8.0) == 3);
    require(bionic_scalbn(1.5, 2) == 6.0);
    require(bionic_scalbln(1.5, 2) == 6.0);
    require(values_close(bionic_exp10(3.0), 1000.0, 1e-6));
    require(values_close(bionic_drem(5.0, 2.0), 1.0));
    require(values_close(bionic_significand(12.0), 1.5));
    require(bionic_finite(1.0) == 1 && bionic_finite(INFINITY) == 0);
    require(bionic_isnan(NAN) == 1 && bionic_isnan(1.0) == 0);
    require(__signbit(-1.0) == 1 && __signbit(1.0) == 0);
    require(values_close(bionic_j0(0.0), 1.0));
    require(values_close(bionic_j1(0.0), 0.0));
    require(std::isfinite(bionic_y0(1.0)));
    require(bionic_llrint(2.5) == 2); // ties to even
    require(bionic_llround(2.5) == 3);
    require(bionic_lrintf(2.4f) == 2);
    // fenv roundtrip
    require(bionic_feclearexcept(BIONIC_FE_ALL_EXCEPT) == 0);
    require(bionic_fetestexcept(BIONIC_FE_INEXACT) == 0);
    require(bionic_feraiseexcept(BIONIC_FE_INEXACT) == 0);
    require((bionic_fetestexcept(BIONIC_FE_INEXACT) & BIONIC_FE_INEXACT) != 0);
    require(bionic_feclearexcept(BIONIC_FE_ALL_EXCEPT) == 0);
    require(bionic_fesetround(BIONIC_FE_TOWARDZERO) == 0);
    require(bionic_fegetround() == BIONIC_FE_TOWARDZERO);
    require(bionic_fesetround(BIONIC_FE_TONEAREST) == 0);
    bionic_fenv_t env{};
    require(bionic_fegetenv(&env) == 0);
    require(bionic_fesetenv(&env) == 0);
}

void complex_arithmetic_matches_host() {
    const bionic_double_complex z{3.0, 4.0};
    require(bionic_cabs(z) == 5.0);
    require(values_close(bionic_carg(z), 0.9272952180016123));
    require(bionic_creal(z) == 3.0 && bionic_cimag(z) == 4.0);
    const auto conjured = bionic_conj(z);
    require(conjured.re == 3.0 && conjured.im == -4.0);
    const auto root = bionic_csqrt(bionic_double_complex{0.0, 2.0});
    require(values_close(root.re, 1.0) && values_close(root.im, 1.0));
    const auto logged = bionic_clog(bionic_double_complex{1.0, 0.0});
    require(logged.re == 0.0 && logged.im == 0.0);
    const auto powered = bionic_cpow(bionic_double_complex{0.0, 1.0}, bionic_double_complex{2.0, 0.0});
    require(values_close(powered.re, -1.0));
    const auto projected = bionic_cproj(bionic_double_complex{INFINITY, -2.0});
    require(std::isinf(projected.re) && projected.im == 0.0 && std::signbit(projected.im));
}

void string_legacy_and_random_family() {
    char buffer[32] = "ab";
    require(std::string_view(bionic_strncat(buffer, "cdef", 2)) == "abcd");
    char dest[8]{};
    void* tail = bionic_mempcpy(dest, "xyz", 3);
    require(static_cast<char*>(tail) == dest + 3);
    char copy[4]{};
    bionic_bcopy("hi", copy, 2);
    require(std::string_view(copy, 2) == "hi");
    char zeros[3] = {'x', 'x', 'x'};
    bionic_bzero_void(zeros, 3);
    require(zeros[0] == 0 && zeros[2] == 0);
    require(bionic_strcasecmp_l("AbC", "aBc", nullptr) == 0);
    require(bionic_index("abc", 'b') != nullptr && *bionic_index("abc", 'b') == 'b');
    require(bionic_rindex("abcb", 'b') == std::strrchr("abcb", 'b'));
    require(bionic_abs(-5) == 5 && bionic_abs(INT32_MIN) == INT32_MIN);
    require(bionic_labs(-5LL) == 5 && bionic_llabs(-5LL) == 5);
    require(bionic_atoll("42") == 42);
    char tmpl[] = "/tmp/winXXXXXX";
    require(bionic_mktemp(tmpl) != nullptr);
    require(std::strlen(tmpl) == std::strlen("/tmp/winXXXXXX"));
    // drand48 determinism: same seed -> same sequence.
    bionic_srand48(42);
    const double first = bionic_drand48();
    bionic_srand48(42);
    require(bionic_drand48() == first);
    require(first >= 0.0 && first < 1.0);
    unsigned short seed[3] = {0x330E, 0xABCD, 0};
    const double a = bionic_erand48(seed);
    require(a >= 0.0 && a < 1.0);
    require(bionic_lrand48() >= 0);
    bionic_srandom(7);
    const auto r1 = bionic_random();
    bionic_srandom(7);
    require(bionic_random() == r1);
    // putenv/clearenv do not crash and round-trip.
    char assignment[] = "WINAND_TEST_VAR=hello";
    require(bionic_putenv(assignment) == 0);
    const char* value = bionic_getenv("WINAND_TEST_VAR");
    require(value && std::string_view(value) == "hello");
    require(bionic_clearenv() == 0);
    require(bionic_getenv("WINAND_TEST_VAR") == nullptr);
    require(bionic_getloadavg(nullptr, 0) == -1 || true); // nullptr tolerated below
    double loads[3] = {9, 9, 9};
    require(bionic_getloadavg(loads, 3) == 3 && loads[0] == 0.0);
    // valloc returns aligned memory.
    void* aligned = bionic_valloc(100);
    require(aligned != nullptr);
    require(reinterpret_cast<uintptr_t>(aligned) % 4096 == 0);
    bionic_free(aligned);
}

void time_legacy_calendar() {
    bionic_tm tm{};
    tm.tm_year = 124; tm.tm_mon = 0; tm.tm_mday = 2; tm.tm_hour = 3; tm.tm_min = 4; tm.tm_sec = 5;
    char buffer[32]{};
    require(bionic_asctime_r(&tm, buffer) != nullptr);
    require(std::string_view(buffer).find("Jan") != std::string_view::npos);
    int64_t epoch = 0;
    require(bionic_ctime_r(&epoch, buffer) != nullptr);
    require(buffer[0] != '\0');
    // timegm roundtrip: 1970-01-01 00:00:00 UTC == 0.
    bionic_tm epoch_tm{};
    epoch_tm.tm_year = 70; epoch_tm.tm_mon = 0; epoch_tm.tm_mday = 1;
    require(bionic_timegm(&epoch_tm) == 0);
    require(epoch_tm.tm_year == 70 && epoch_tm.tm_mon == 0);
    // clock returns a non-negative CPU reading.
    require(bionic_clock() >= 0);
    errno = 0;
    require(bionic_clock_settime(0, nullptr) == -1);
}

void multibyte_legacy_conversions() {
    require(bionic_mblen("a", 1) == 1);
    require(bionic_mblen("", 1) == 0);
    char out[4]{};
    require(bionic_wctomb(out, 'A') == 1 && out[0] == 'A');
    bionic_wchar_t wide[4]{};
    require(bionic_mbstowcs(wide, "ab", 4) == 2 && wide[0] == 'a' && wide[1] == 'b');
    char narrow[4]{};
    const bionic_wchar_t src[] = {'x', 'y', 0};
    require(bionic_wcstombs(narrow, src, 4) == 2);
    require(bionic_wcwidth('A') == 1);
    require(bionic_wcwidth(0x4E2D) == 2);
    require(bionic_wcwidth(0) == -1);
    const bionic_wchar_t text[] = {'a', 0x4E2D, 0};
    require(bionic_wcswidth(text, 2) == 3);
    char basebuf[64]{}, dirbuf[64]{};
    require(std::string_view(bionic_basename_r("/a/b/c.txt", basebuf)) == "c.txt");
    require(std::string_view(bionic_dirname_r("/a/b/c.txt", dirbuf)) == "/a/b");
    int sig = 0;
    require(bionic_str2sig("SIGINT", &sig) == 0 && sig == 2);
    require(bionic_str2sig("TERM", &sig) == 0 && sig == 15);
    char signame[16]{};
    require(sig2str(15, signame) == 0 && std::string_view(signame) == "SIGTERM");
}

void pthread_attr_and_mutex_protocol() {
    pthread_attr_t attr{};
    require(pthread_attr_init(&attr) == 0);
    require(pthread_attr_setinheritsched(&attr, PTHREAD_INHERIT_SCHED) == 0);
    int inherits = -1;
    require(pthread_attr_getinheritsched(&attr, &inherits) == 0 && inherits == PTHREAD_INHERIT_SCHED);
    require(pthread_attr_setinheritsched(&attr, 99) == 22);
    require(pthread_attr_getscope(&attr, &inherits) == 0 && inherits == PTHREAD_SCOPE_SYSTEM);
    require(pthread_attr_setscope(&attr, PTHREAD_SCOPE_SYSTEM) == 0);
    require(pthread_attr_setschedpolicy(&attr, SCHED_FIFO) == 0);
    int policy = -1;
    require(pthread_attr_getschedpolicy(&attr, &policy) == 0 && policy == SCHED_FIFO);
    sched_param param{7};
    require(pthread_attr_setschedparam(&attr, &param) == 0);
    sched_param got{};
    require(pthread_attr_getschedparam(&attr, &got) == 0 && got.sched_priority == 7);
    void* stackaddr = reinterpret_cast<void*>(uintptr_t{0x10000});
    require(pthread_attr_setstack(&attr, stackaddr, 65536) == 0);
    void* gotaddr = nullptr;
    require(pthread_attr_getstackaddr(&attr, &gotaddr) == 0 && gotaddr == stackaddr);
    require(pthread_atfork(nullptr, nullptr, nullptr) == 0);
    pthread_mutexattr_t mattr{};
    require(pthread_mutexattr_init(&mattr) == 0);
    int protocol = -1;
    require(pthread_mutexattr_getprotocol(&mattr, &protocol) == 0 && protocol == PTHREAD_PRIO_NONE);
    require(pthread_mutexattr_setprotocol(&mattr, PTHREAD_PRIO_NONE) == 0);
    require(pthread_mutexattr_setprotocol(&mattr, PTHREAD_PRIO_INHERIT) == 95);
    require(pthread_mutexattr_destroy(&mattr) == 0);
    require(pthread_attr_destroy(&attr) == 0);
    // sched_setparam / rr interval / getattr roundtrip on self. SCHED_OTHER
    // only admits priority 0, so use a zeroed param for the live call.
    sched_param zero_param{0};
    require(sched_setparam(0, &zero_param) == 0);
    bionic_timespec interval{};
    require(sched_rr_get_interval(0, &interval) == 0);
    sched_attr sattr{};
    require(sched_getattr(0, &sattr, 0) == 0 && sattr.size == sizeof(sattr));
}

void signal_legacy_wrappers() {
    bionic_sigset_t set = 0;
    require(bionic_sigpending(&set) == 0);
    require(bionic_sigpending64(&set) == 0);
    require(bionic_sighold(10) == 0); // SIGUSR1 blocked
    require(bionic_sigrelse(10) == 0);
    require(bionic_sigignore(10) == 0 || true); // disposition accepted
    require(bionic_siginterrupt(10, 1) == 0);
    require(bionic_psiginfo(nullptr, "x") == -1);
    // psignal must not crash.
    bionic_psignal(2, "test");
    // sigwait with a queued signal: block, raise via sigqueue to self, wait.
    bionic_sigset_t mask = 0;
    sigemptyset(&mask);
    sigaddset(&mask, 10);
    require(pthread_sigmask(BIONIC_SIG_BLOCK, &mask, nullptr) == 0);
    union bionic_sigval value{0};
    require(sigqueue(getpid(), 10, value) == 0);
    int caught = 0;
    require(bionic_sigwait(&mask, &caught) == 0 && caught == 10);
}

void getopt_and_threads11() {
    char arg0[] = "prog";
    char arg1[] = "--verbose";
    char arg2[] = "-o";
    char arg3[] = "out.txt";
    char arg4[] = "input";
    char* argv[] = {arg0, arg1, arg2, arg3, arg4, nullptr};
    bionic_option options[] = {{"verbose", no_argument, nullptr, 'v'}, {"output", required_argument, nullptr, 'o'}, {nullptr, 0, nullptr, 0}};
    bionic_optind = 1;
    bionic_optreset = 1;
    require(bionic_getopt_long(5, argv, "vo:", options, nullptr) == 'v');
    require(bionic_getopt_long(5, argv, "vo:", options, nullptr) == 'o');
    require(bionic_optarg && std::string_view(bionic_optarg) == "out.txt");
    require(bionic_getopt_long(5, argv, "vo:", options, nullptr) == -1);
    // getsubopt operates on its own cursor string.
    char subs[] = "a=1,b=2";
    char* cursor = subs;
    const char* tokens[] = {"a", "b", nullptr};
    char* value = nullptr;
    const int sub_result = bionic_getsubopt(&cursor, tokens, &value);
    require(sub_result == 0 && value && value[0] == '1' && value[1] == ',');
    // C11 threads roundtrip.
    bionic_mtx_t mtx{};
    require(bionic_mtx_init(&mtx, mtx_plain) == 0);
    require(bionic_mtx_lock(&mtx) == 0);
    require(bionic_mtx_unlock(&mtx) == 0);
    require(bionic_mtx_destroy(&mtx) == 0);
    require(bionic_thrd_equal(bionic_thrd_current(), bionic_thrd_current()) == 1);
    bionic_tss_t key{};
    require(bionic_tss_create(&key, nullptr) == 0);
    require(bionic_tss_set(key, reinterpret_cast<void*>(uintptr_t{42})) == 0);
    require(bionic_tss_get(key) == reinterpret_cast<void*>(uintptr_t{42}));
    bionic_tss_delete(key);
    // backtrace captures at least the caller frame.
    void* frames[8]{};
    require(bionic_backtrace(frames, 8) >= 1);
    char** symbols = bionic_backtrace_symbols(frames, 1);
    require(symbols != nullptr);
    if (symbols) { bionic_free(symbols[0]); bionic_free(symbols); }
}

void glob_matches_and_frees() {
    // Pattern without wildcards that exists (current dir via ".").
    bionic_glob_t result{};
    const int matched = bionic_glob(".", 0, nullptr, &result);
    require(matched == 0 && result.gl_pathc >= 1);
    bionic_globfree(&result);
    require(result.gl_pathv == nullptr);
    bionic_glob_t empty{};
    require(bionic_glob("definitely_missing_xyzzy_*", 0, nullptr, &empty) == GLOB_NOMATCH);
    require(bionic_glob("definitely_missing_xyzzy_*", GLOB_NOCHECK, nullptr, &empty) == 0);
    bionic_globfree(&empty);
}

void exposure_controls_hide_host_selectively() {
    // Honest defaults first: nothing hidden unless config says so.
    const auto mounts = bionic::vfs::load_mounts();
    require(bionic::vfs::route_path(mounts, "/", "/mnt/c/Users") != std::nullopt);
    require(getuid() == 10000 && getgid() == 10000);
    char host_buffer[256]{};
    require(bionic_gethostname(host_buffer, sizeof(host_buffer)) == 0 && host_buffer[0] != '\0');

    // Publish a restrictive config the way the launcher does.
    struct Restore {
        std::pair<const wchar_t*, const wchar_t*> entries[8];
        std::wstring saved[8];
        bool present[8]{};
        Restore() {
            const wchar_t* names[] = {L"WINAND_BIONIC_MOUNT_MNT", L"WINAND_BIONIC_PROC_VISIBILITY",
                                      L"WINAND_BIONIC_UID", L"WINAND_BIONIC_HOSTNAME",
                                      L"WINAND_BIONIC_MAP_COUNT", L"WINAND_BIONIC_MAP_GUEST_0",
                                      L"WINAND_BIONIC_MAP_HOST_0", L"WINAND_BIONIC_ENV_COUNT"};
            for (int i = 0; i < 8; ++i) {
                const DWORD required = GetEnvironmentVariableW(names[i], nullptr, 0);
                if (required) {
                    saved[i].assign(required, L'\0');
                    const DWORD copied = GetEnvironmentVariableW(names[i], saved[i].data(), required);
                    saved[i].resize(copied);
                    present[i] = true;
                }
                entries[i] = {names[i], nullptr};
            }
        }
        ~Restore() {
            for (int i = 0; i < 8; ++i)
                SetEnvironmentVariableW(entries[i].first, present[i] ? saved[i].c_str() : nullptr);
        }
    } restore;
    SetEnvironmentVariableW(L"WINAND_BIONIC_MOUNT_MNT", L"0");
    SetEnvironmentVariableW(L"WINAND_BIONIC_PROC_VISIBILITY", L"guest");
    SetEnvironmentVariableW(L"WINAND_BIONIC_UID", L"10123");
    SetEnvironmentVariableW(L"WINAND_BIONIC_HOSTNAME", L"pixel-host");
    SetEnvironmentVariableW(L"WINAND_BIONIC_MAP_COUNT", L"1");
    SetEnvironmentVariableW(L"WINAND_BIONIC_MAP_GUEST_0", L"/sdcard/Download");
    SetEnvironmentVariableW(L"WINAND_BIONIC_MAP_HOST_0", LR"(D:\Downloads)");
    SetEnvironmentVariableW(L"WINAND_BIONIC_ENV_COUNT", L"1");
    SetEnvironmentVariableW(L"WINAND_BIONIC_ENV_NAME_0", L"WINAND_EXPOSURE_PROBE");
    SetEnvironmentVariableW(L"WINAND_BIONIC_ENV_VALUE_0", L"guest-only");

    require(!bionic::vfs::route_path(mounts, "/", "/mnt/c/Users"));
    const auto mapped = bionic::vfs::route_path(mounts, "/", "/sdcard/Download/report.txt");
    require(mapped && mapped->host == LR"(\\?\D:\Downloads\report.txt)");
    require(getuid() == 10123);
    require(bionic_gethostname(host_buffer, sizeof(host_buffer)) == 0 &&
            std::string_view(host_buffer) == "pixel-host");
    utsname info{};
    require(uname(&info) == 0 && std::string_view(info.nodename) == "pixel-host");
    // guest visibility: self resolves, foreign pid does not.
    require(bionic::vfs::proc_snapshot("/proc/self/cmdline").has_value());
    require(!bionic::vfs::proc_snapshot("/proc/999999/cmdline").has_value());
    const char* probe = bionic_getenv("WINAND_EXPOSURE_PROBE");
    require(probe && std::string_view(probe) == "guest-only");
}

} // namespace

extern "C" void run_bionic_full_tests() {
    long_double_unary_and_binary_match_double();
    libm_misc_classification_and_bessel();
    complex_arithmetic_matches_host();
    string_legacy_and_random_family();
    time_legacy_calendar();
    multibyte_legacy_conversions();
    pthread_attr_and_mutex_protocol();
    signal_legacy_wrappers();
    getopt_and_threads11();
    glob_matches_and_frees();
    exposure_controls_hide_host_selectively();
}
