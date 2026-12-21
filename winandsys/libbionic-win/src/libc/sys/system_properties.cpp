#include "libc/sys/system_properties.h"
#include "libc/guest_callback.h"
#include "libc/errno.h"
#include "libc/android/api-level.h"

#include <algorithm>
#include <chrono>
#include <charconv>
#include <condition_variable>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <vector>

struct prop_info {
    std::string name;
    std::string value;
    uint32_t serial;
};

namespace {

std::mutex mutex;
std::condition_variable changed;
std::map<std::string, prop_info, std::less<>> properties;
uint32_t area_serial;

bool valid_name(std::string_view name) {
    return !name.empty() && name.front() != '.' && name.back() != '.' &&
        name.find("..") == name.npos && std::ranges::all_of(name, [](unsigned char ch) {
            return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-' || ch == '@' ||
                ch == ':';
        });
}

uint32_t serial_for(std::string_view value, uint32_t previous) {
    if (value.size() >= PROP_VALUE_MAX) return 1u << 16;
    return (static_cast<uint32_t>(value.size()) << 24) | ((previous + 2) & 0x00fffffe);
}

int set_property(const char* name, const char* value, bool seed) {
    if (!name || !value || !valid_name(name)) return -1;
    const bool read_only = std::string_view(name).starts_with("ro.");
    if (std::strlen(value) >= PROP_VALUE_MAX && (!seed || !read_only)) return -1;
    try {
        {
            std::lock_guard lock(mutex);
            const auto entry = properties.find(name);
            if (entry == properties.end()) {
                properties.emplace(name, prop_info{name, value, serial_for(value, 0)});
            } else {
                if (seed) return 0;
                if (read_only) return -1;
                entry->second.value = value;
                entry->second.serial = serial_for(value, entry->second.serial);
            }
            ++area_serial;
        }
        changed.notify_all();
        return 0;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

int copy_value(const prop_info* property, char* output) {
    constexpr std::string_view legacy_long_value = "Must use __system_property_read_callback() to read";
    std::string_view value = property ? std::string_view(property->value) : std::string_view{};
    if (value.size() >= PROP_VALUE_MAX) value = legacy_long_value;
    if (!value.empty()) std::memcpy(output, value.data(), value.size());
    output[value.size()] = '\0';
    return static_cast<int>(value.size());
}

} // namespace

int __system_properties_init() {
    // The runtime seeds the process-wide property area before loading guests.
    return 0;
}

int winand_property_seed(const char* name, const char* value) {
    return set_property(name, value, true);
}

int __system_properties_zygote_reload() {
    // The process-local property area has no zygote override store.
    return -1;
}

int __system_property_foreach(bionic_property_visitor callback, void* cookie) {
    if (!callback) return -1;
    std::vector<const prop_info*> snapshot;
    try {
        std::lock_guard lock(mutex);
        snapshot.reserve(properties.size());
        for (const auto& entry : properties) snapshot.push_back(&entry.second);
    } catch (const std::bad_alloc&) {
        return -1;
    }
    for (const auto* property : snapshot) {
        if (!winand_invoke_guest_callback(callback, property, cookie)) {
            errno = 14;
            return -1;
        }
    }
    return 0;
}

int __system_property_set(const char* name, const char* value) {
    return set_property(name, value, false);
}

const prop_info* __system_property_find(const char* name) {
    if (!name) return nullptr;
    std::lock_guard lock(mutex);
    const auto entry = properties.find(name);
    return entry == properties.end() ? nullptr : &entry->second;
}

int __system_property_get(const char* name, char* value) {
    std::lock_guard lock(mutex);
    const auto entry = properties.find(name);
    return copy_value(entry == properties.end() ? nullptr : &entry->second, value);
}

int __system_property_read(const prop_info* property, char* name, char* value) {
    std::lock_guard lock(mutex);
    if (name) {
        const auto length = (std::min)(property->name.size(), size_t{PROP_NAME_MAX - 1});
        std::memcpy(name, property->name.data(), length);
        name[length] = '\0';
    }
    return copy_value(property, value);
}

void __system_property_read_callback(const prop_info* property, winand_property_callback callback,
                                     void* cookie) {
    if (!property || !callback) return;
    if (property->name.starts_with("ro.")) {
        (void)winand_invoke_guest_callback(callback, cookie, property->name.c_str(),
            property->value.c_str(), property->serial);
        return;
    }
    char value[PROP_VALUE_MAX];
    uint32_t serial;
    {
        std::lock_guard lock(mutex);
        copy_value(property, value);
        serial = property->serial;
    }
    (void)winand_invoke_guest_callback(callback, cookie, property->name.c_str(),
        value, serial);
}

uint32_t __system_property_serial(const prop_info* property) {
    std::lock_guard lock(mutex);
    return property->serial;
}

uint32_t __system_property_area_serial() {
    std::lock_guard lock(mutex);
    return area_serial;
}

bool __system_property_wait(const prop_info* property, uint32_t old_serial, uint32_t* new_serial,
                           const bionic_timespec* timeout) {
    std::unique_lock lock(mutex);
    const auto serial = [&] { return property ? property->serial : area_serial; };
    const auto updated = [&] { return serial() != old_serial; };
    if (!timeout) {
        changed.wait(lock, updated);
    } else {
        using namespace std::chrono;
        if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 || timeout->tv_nsec >= 1000000000)
            return false;
        const auto maximum = steady_clock::time_point::max() - steady_clock::now();
        const auto duration = timeout->tv_sec >= duration_cast<seconds>(maximum).count()
            ? maximum : seconds(timeout->tv_sec) + nanoseconds(timeout->tv_nsec);
        if (!changed.wait_for(lock, duration, updated)) return false;
    }
    *new_serial = serial();
    return true;
}

int __system_property_area_init() {
    return 0;
}

int __system_property_set_filename(const char* filename) {
    (void)filename;
    return 0;
}

int __system_property_add(const char* name, unsigned int name_length, const char* value, unsigned int value_length) {
    if (!name || !value) return -1;
    const std::string key(name, name_length);
    const std::string text(value, value_length);
    return set_property(key.c_str(), text.c_str(), false);
}

int __system_property_update(prop_info* property, const char* value, unsigned int value_length) {
    if (!property || !value) return -1;
    const std::string text(value, value_length);
    return set_property(property->name.c_str(), text.c_str(), false);
}

const prop_info* __system_property_find_nth(unsigned int n) {
    std::lock_guard lock(mutex);
    unsigned int index = 0;
    for (const auto& entry : properties) {
        if (index++ == n) return &entry.second;
    }
    return nullptr;
}

uint32_t __system_property_wait_any(uint32_t old_serial) {
    std::unique_lock lock(mutex);
    const uint32_t* observed = &area_serial;
    changed.wait(lock, [&] { return *observed != old_serial; });
    return *observed;
}

int android_get_device_api_level() {
    char value[PROP_VALUE_MAX];
    const int length = __system_property_get("ro.build.version.sdk", value);
    int sdk;
    const auto parsed = std::from_chars(value, value + length, sdk);
    return parsed.ec == std::errc{} && parsed.ptr == value + length && sdk > 0 ? sdk : -1;
}
