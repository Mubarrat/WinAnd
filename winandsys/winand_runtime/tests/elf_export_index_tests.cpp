#include "elf_export_index.h"

#include <string>
#include <vector>

int main() {
    const std::vector<std::string> entries{"zeta", "alpha", "zeta", "beta", ""};
    winand::elf::ExportIndex index;
    index.Build(entries, [](const auto& name) -> const std::string& { return name; });
    if (index.Find("zeta") != 0 || index.Find("alpha") != 1 || index.Find("beta") != 3 ||
        index.Find("") != 4 || index.Find("missing")) return 1;
    const std::vector<std::string> other{"new"};
    index.Build(other, [](const auto& name) -> const std::string& { return name; });
    return index.Find("new") == 0 && !index.Find("zeta") ? 0 : 1;
}
