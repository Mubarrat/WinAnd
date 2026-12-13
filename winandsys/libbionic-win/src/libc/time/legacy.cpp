#include "libc/time.h"
#include "libc/sys/time.h"

#include <cstdio>
#include <cstring>
#include <ctime>

#include "libc/errno.h"

namespace {
thread_local char ctime_buffer[26];
thread_local char asctime_buffer[26];
constexpr const char* weekday_names[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
constexpr const char* month_names[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                       "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

void format_tm(const bionic_tm* tm, char* out) {
    // "Www Mmm dd hh:mm:ss yyyy\n" with space-padded day.
    std::snprintf(out, 26, "%s %s %2d %02d:%02d:%02d %04d\n",
                  weekday_names[tm->tm_wday % 7], month_names[tm->tm_mon % 12],
                  tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec, tm->tm_year + 1900);
}
} // namespace

char* bionic_asctime_r(const bionic_tm* tm, char* buffer) {
    if (!tm || !buffer) { errno = 14; return nullptr; }
    format_tm(tm, buffer);
    return buffer;
}

char* bionic_ctime_r(const int64_t* seconds, char* buffer) {
    if (!seconds || !buffer) { errno = 14; return nullptr; }
    bionic_tm tm{};
    if (!bionic_localtime_r(seconds, &tm)) return nullptr;
    format_tm(&tm, buffer);
    return buffer;
}

char* bionic_asctime(const bionic_tm* tm) {
    return bionic_asctime_r(tm, asctime_buffer);
}

char* bionic_ctime(const int64_t* seconds) {
    return bionic_ctime_r(seconds, ctime_buffer);
}

int64_t bionic_timegm(bionic_tm* tm) {
    if (!tm) { errno = 14; return -1; }
    // Civil-date to days algorithm (Howard Hinnant), exact for all years.
    int64_t year = static_cast<int64_t>(tm->tm_year) + 1900;
    const int month = tm->tm_mon + 1;
    year -= month <= 2 ? 1 : 0;
    const int64_t era = (year >= 0 ? year : year - 399) / 400;
    const int64_t yoe = year - era * 400;
    const int64_t doy = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + tm->tm_mday - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = era * 146097 + doe - 719468;
    const int64_t seconds = days * 86400 + static_cast<int64_t>(tm->tm_hour) * 3600 +
                            static_cast<int64_t>(tm->tm_min) * 60 + tm->tm_sec;
    bionic_tm copy{};
    if (!bionic_gmtime_r(&seconds, &copy)) return -1;
    *tm = copy;
    return seconds;
}

int64_t bionic_timelocal(bionic_tm* tm) {
    return bionic_mktime(tm);
}

int64_t bionic_clock(void) {
    // CLOCKS_PER_SEC is 1e6 on Android; use process CPU time via clock_gettime.
    bionic_timespec ts{};
    if (clock_gettime(2 /* CLOCK_PROCESS_CPUTIME_ID */, &ts) != 0) return -1;
    return ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}
// (clock() export alias is added in libc.def.)

int bionic_clock_settime(int clock, const bionic_timespec* time) {
    (void)clock; (void)time;
    errno = 1; // EPERM: guests cannot set the host clock
    return -1;
}

int bionic_settimeofday(const bionic_timeval* tv, const void*) {
    (void)tv;
    errno = 1;
    return -1;
}

int bionic_adjtimex(void*) {
    errno = 38;
    return -1;
}

int64_t bionic_times(void* buf) {
    (void)buf;
    bionic_timespec ts{};
    if (clock_gettime(2 /* CLOCK_PROCESS_CPUTIME_ID */, &ts) != 0) return -1;
    return ts.tv_sec + ts.tv_nsec / 1000000000;
}

int bionic_ftime(void* buf) {
    (void)buf;
    errno = 38;
    return -1;
}
