#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace winand::stub {

struct RuntimeCatalog {
    std::vector<std::filesystem::path> folders;
    std::optional<size_t> preferred;
    std::wstring error;
};

class RuntimeCommand {
public:
    explicit RuntimeCommand(const std::filesystem::path& app);
    RuntimeCatalog List() const;
    bool MarkDefault(const std::filesystem::path& folder) const;

private:
    std::optional<std::string> Run(std::wstring arguments) const;

    std::filesystem::path executable_;
};

} // namespace winand::stub
