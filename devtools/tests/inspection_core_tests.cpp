#include "source_paths.h"
#include "local_selection.h"
#include "value_path.h"
#include "debug_values.h"

#include <fstream>
#include <iostream>
#include <stdexcept>
#include <chrono>

using namespace winand::devtools;

namespace {
void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
struct Local {
    std::wstring name, value;
    uint64_t address = 0, module = 1;
    unsigned type = 1;
    bool expandable = false;
    uint64_t pointee = 0;
    std::wstring unavailable_reason;
};
void Locals() {
    const Local usable{L"x", L"42", 0x1000, 1, 1, false, 0, {}};
    const Local missing{L"x", L"<unavailable>", 0, 1, 0, false, 0, L"No PDB type information"};
    for (const auto& input : {std::vector{usable, missing}, std::vector{missing, usable}, std::vector{usable, usable}}) {
        const auto result = SelectLocals(input);
        Check(result.size() == 1 && result[0].value == L"42" && result[0].unavailable_reason.empty(), "Merge duplicate provider records");
    }
    const auto different = SelectLocals(std::vector{usable, Local{L"x", L"43", 0x2000, 1, 1, false, 0, {}}, usable});
    Check(different.size() == 1 && !different[0].address && !different[0].unavailable_reason.empty(), "Reject ambiguous live locations");
}
void Paths() {
    auto p = ParseValuePath(L"* ptr->items[12].value");
    Check(p && p->root == L"ptr" && p->steps.size() == 5 && p->steps[2].index == 12, "Member pointer array path");
    Check(ParseValuePath(L" x ")->root == L"x", "Trim hover expression");
    for (auto input : {L"", L"call()", L"ptr[4294967296]", L"ptr[-1]", L"x=1", L"foo..bar", L"a[1"})
        Check(!ParseValuePath(input), "Reject unsupported or unsafe syntax");
    const ValueLookup lookup = [](auto name) -> std::optional<std::wstring> { if (name == L"ptr->value") return L"42"; return {}; };
    Check(EvaluateCondition(L"ptr->value == 42", lookup) == true, "Arrow not interpreted as comparison");
}
void Sources() {
    const auto root = std::filesystem::temp_directory_path() / ("winand-source-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path,ec); } } cleanup{root};
    std::filesystem::create_directories(root / "src" / "engine");
    std::ofstream(root / "src" / "engine" / "main.cpp") << "int main() {}";
    SourcePaths paths;
    paths.AddRoot(root);
    const auto candidates = paths.Candidates(L"F:/build/WinAnd/src/engine/main.cpp");
    Check(candidates.size() == 1 && std::filesystem::equivalent(candidates.front(),root / "src" / "engine" / "main.cpp"), "Relocated source candidate");
    Check(paths.Candidates(L"F:/build/../main.cpp").empty(), "Reject path traversal");
    std::ofstream(root / "main.cpp") << "other source";
    Check(paths.Candidates(L"F:/build/WinAnd/src/engine/main.cpp").size() == 2, "Keep ambiguity for checksum verification");
}
} // namespace

int main() {
    try { Locals(); Paths(); Sources(); std::cout << "Inspection core tests passed\n"; return 0; }
    catch (const std::exception& failure) { std::cerr << failure.what() << '\n'; return 1; }
}
