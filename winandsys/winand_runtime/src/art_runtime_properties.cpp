#include "art_runtime_properties.h"

#include "libc/sys/system_properties.h"

#include <string_view>
#include <utility>

namespace winand::runtime {

bool ConfigureBrokerServiceManager(std::wstring& error) {
    constexpr std::pair<const char*, const char*> properties[]{
        {"servicemanager.installed", "true"},
        {"servicemanager.ready", "true"},
    };
    for (const auto& [name, expected] : properties) {
        if (__system_property_set(name, expected) != 0) {
            error = L"Could not publish the WinAnd Binder broker as the Android ServiceManager.";
            return false;
        }
        char value[PROP_VALUE_MAX]{};
        if (__system_property_get(name, value) < 0 || std::string_view(value) != expected) {
            error = L"The Android ServiceManager readiness property did not take effect.";
            return false;
        }
    }
    return true;
}

} // namespace winand::runtime
