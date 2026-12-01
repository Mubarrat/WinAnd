#include "dap_adapter.h"

#include <charconv>
#include <cstdio>
#include <string_view>

int main(int argc, char** argv) {
    winand::devtools::DapAdapter adapter;
    if (argc == 1) return adapter.Run();
    if (argc == 3 && std::string_view(argv[1]) == "--tcp") {
        const std::string_view argument(argv[2]);
        unsigned port = 0;
        const auto parsed = std::from_chars(argument.data(), argument.data() + argument.size(), port);
        if (parsed.ec == std::errc{} && parsed.ptr == argument.data() + argument.size() && port <= 65535)
            return adapter.Run(true, static_cast<unsigned short>(port));
    }
    std::fputs("Usage: winand_devtools_adapter [--tcp PORT]\n", stderr);
    return 2;
}
