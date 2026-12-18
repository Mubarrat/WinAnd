#include "native_preparation.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void require(bool condition) {
    if (!condition) throw std::runtime_error("ELF function range test failed");
}

void includes_local_assembly_ranges_with_unwind_ranges() {
    constexpr std::string_view unwind = R"(
FDE {
  initial_location: 0x100
  address_range: 0x10
}
)";
    constexpr std::string_view symbols = R"(
Symbol {
  Name: covered_label (1)
  Value: 0x105
  Size: 0
  Binding: Local (0x0)
  Type: None (0x0)
  Section: .text (0x1)
}
Symbol {
  Name: NterpNewInstance (2)
  Value: 0x200
  Size: 0
  Binding: Local (0x0)
  Type: None (0x0)
  Section: .text (0x1)
}
Symbol {
  Name: NterpNewArray (3)
  Value: 0x220
  Size: 0
  Binding: Local (0x0)
  Type: None (0x0)
  Section: .text (0x1)
}
Symbol {
  Name: global_label (4)
  Value: 0x240
  Size: 0
  Binding: Global (0x1)
  Type: None (0x0)
  Section: .text (0x1)
}
Symbol {
  Name: data_label (5)
  Value: 0x300
  Size: 0
  Binding: Local (0x0)
  Type: None (0x0)
  Section: .rodata (0x2)
}
Symbol {
  Name: SizedFunction (6)
  Value: 0x400
  Size: 8
  Binding: Local (0x0)
  Type: Function (0x2)
  Section: .text (0x1)
}
)";
    const auto ranges = winand::cli::ParseElfFunctionRanges(unwind, symbols);
    require(ranges.size() == 4);
    require(ranges[0] == std::pair<uint64_t, uint64_t>{0x100, 0x110});
    require(ranges[1] == std::pair<uint64_t, uint64_t>{0x200, 0x220});
    require(ranges[2] == std::pair<uint64_t, uint64_t>{0x220, 0x240});
    require(ranges[3] == std::pair<uint64_t, uint64_t>{0x400, 0x408});
}

void rejects_malformed_unwind_ranges() {
    bool rejected = false;
    try {
        (void)winand::cli::ParseElfFunctionRanges(
            "FDE {\n initial_location: 0xnope\n address_range: 0x10\n}\n", {});
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected);
}

} // namespace

int main() {
    try {
        includes_local_assembly_ranges_with_unwind_ranges();
        rejects_malformed_unwind_ranges();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
