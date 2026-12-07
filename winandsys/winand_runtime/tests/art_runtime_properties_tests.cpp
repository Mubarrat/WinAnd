#include "art_runtime_properties.h"

#include "libc/sys/system_properties.h"

#include <cstdlib>
#include <iostream>
#include <string_view>

int main() {
    for (const auto* property : {"servicemanager.installed", "servicemanager.ready"}) {
        if (__system_property_set(property, "false") != 0) {
            std::cerr << "could not seed the Android image property" << std::endl;
            return EXIT_FAILURE;
        }
    }

    std::wstring error;
    if (!winand::runtime::ConfigureBrokerServiceManager(error)) {
        std::wcerr << L"broker ServiceManager selection failed: " << error << std::endl;
        return EXIT_FAILURE;
    }

    for (const auto* property : {"servicemanager.installed", "servicemanager.ready"}) {
        char value[PROP_VALUE_MAX]{};
        if (__system_property_get(property, value) != 4 || std::string_view(value) != "true") {
            std::cerr << "the WinAnd broker is not published as the Android ServiceManager" << std::endl;
            return EXIT_FAILURE;
        }
    }
    if (!winand::runtime::ConfigureBrokerServiceManager(error)) {
        std::wcerr << L"repeated broker selection failed: " << error << std::endl;
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
