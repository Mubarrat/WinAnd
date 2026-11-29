#include "libc/time.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <locale.h>
#include <mutex>
#include <new>
#include <string>

#include "libc/errno.h"

namespace {

static_assert(sizeof(bionic_tm) == 56 && offsetof(bionic_tm, tm_gmtoff) == 40);
thread_local bionic_tm calendar;
thread_local char zone_name[128];
char standard_zone[128];
char daylight_zone[128];
std::mutex timezone_mutex;

void ignore_invalid_format(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {}

void copy_calendar(bionic_tm& out, const std::tm& tm, int64_t offset, const char* zone) {
    out = {tm.tm_sec, tm.tm_min, tm.tm_hour, tm.tm_mday, tm.tm_mon, tm.tm_year,
           tm.tm_wday, tm.tm_yday, tm.tm_isdst, offset, zone};
}

} // namespace

extern "C" {
int64_t bionic_timezone;
int bionic_daylight;
char* bionic_tzname[2]{standard_zone, daylight_zone};
}

void bionic_tzset() {
    std::lock_guard lock(timezone_mutex);
    _tzset();
    long seconds_west = 0;
    int observes_daylight = 0;
    _get_timezone(&seconds_west);
    _get_daylight(&observes_daylight);
    bionic_timezone = seconds_west;
    bionic_daylight = observes_daylight;
    size_t required;
    if (_get_tzname(&required, standard_zone, sizeof(standard_zone), 0)) standard_zone[0] = '\0';
    if (_get_tzname(&required, daylight_zone, sizeof(daylight_zone), 1)) daylight_zone[0] = '\0';
}

namespace {
struct InitializeTimezone {
    InitializeTimezone() { bionic_tzset(); }
} initialize_timezone;
}

bionic_tm* bionic_gmtime_r(const int64_t* seconds, bionic_tm* out) {
    std::tm value{};
    if (_gmtime64_s(&value, seconds)) {
        errno = 75;
        return nullptr;
    }
    copy_calendar(*out, value, 0, "UTC");
    return out;
}

bionic_tm* bionic_localtime_r(const int64_t* seconds, bionic_tm* out) {
    std::tm value{};
    if (_localtime64_s(&value, seconds)) {
        errno = 75;
        return nullptr;
    }
    long timezone = 0;
    long daylight_bias = 0;
    _get_timezone(&timezone);
    if (value.tm_isdst > 0) _get_dstbias(&daylight_bias);
    size_t required;
    if (_get_tzname(&required, zone_name, sizeof(zone_name), value.tm_isdst > 0 ? 1 : 0))
        zone_name[0] = '\0';
    copy_calendar(*out, value, -static_cast<int64_t>(timezone) - daylight_bias, zone_name);
    return out;
}

bionic_tm* bionic_gmtime(const int64_t* seconds) { return bionic_gmtime_r(seconds, &calendar); }
bionic_tm* bionic_localtime(const int64_t* seconds) { return bionic_localtime_r(seconds, &calendar); }

int64_t bionic_mktime(bionic_tm* tm) {
    std::tm value{tm->tm_sec, tm->tm_min, tm->tm_hour, tm->tm_mday, tm->tm_mon,
                  tm->tm_year, tm->tm_wday, tm->tm_yday, tm->tm_isdst};
    const int64_t seconds = _mktime64(&value);
    if (seconds == -1) { errno = 75; return -1; }
    return bionic_localtime_r(&seconds, tm) ? seconds : -1;
}

double bionic_difftime(int64_t end, int64_t begin) {
    if (end >= begin) return static_cast<double>(static_cast<uint64_t>(end) - static_cast<uint64_t>(begin));
    return -static_cast<double>(static_cast<uint64_t>(begin) - static_cast<uint64_t>(end));
}

size_t bionic_strftime(char* output, size_t size, const char* format, const bionic_tm* tm) {
    try {
        std::string host_format;
        for (const char* cursor = format; *cursor; ++cursor) {
            if (*cursor != '%' || !cursor[1]) {
                host_format.push_back(*cursor);
                continue;
            }
            const char conversion = *++cursor;
            if (conversion == 'z') {
                const auto offset = tm->tm_gmtoff;
                const uint64_t magnitude = offset < 0 ? uint64_t{0} - offset : offset;
                char field[32];
                std::snprintf(field, sizeof(field), "%c%02llu%02llu",
                    offset < 0 ? '-' : '+', static_cast<unsigned long long>(magnitude / 3600),
                    static_cast<unsigned long long>(magnitude / 60 % 60));
                host_format += field;
            } else if (conversion == 'Z') {
                for (const char* zone = tm->tm_zone; zone && *zone; ++zone) {
                    if (*zone == '%') host_format.push_back('%');
                    host_format.push_back(*zone);
                }
            } else {
                host_format.push_back('%');
                host_format.push_back(conversion);
            }
        }
        const std::tm value{tm->tm_sec, tm->tm_min, tm->tm_hour, tm->tm_mday,
            tm->tm_mon, tm->tm_year, tm->tm_wday, tm->tm_yday, tm->tm_isdst};
        const auto locale = _create_locale(LC_TIME, "C");
        if (!locale) { errno = 12; return 0; }
        const auto previous = _set_thread_local_invalid_parameter_handler(ignore_invalid_format);
        const auto written = _strftime_l(output, size, host_format.c_str(), &value, locale);
        _set_thread_local_invalid_parameter_handler(previous);
        _free_locale(locale);
        return written;
    } catch (const std::bad_alloc&) {
        errno = 12;
        return 0;
    }
}

size_t bionic_strftime_l(char* output, size_t size, const char* format, const bionic_tm* tm,
                         bionic_locale_t) {
    return bionic_strftime(output, size, format, tm);
}
