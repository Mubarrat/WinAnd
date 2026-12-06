#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace winand::ipc {

struct RuntimeService {
    std::wstring name;
    std::filesystem::path executable;
    bool enabled{};
    uint64_t revision{};
};

std::wstring NormalizeServiceName(std::wstring name);
std::vector<RuntimeService> ReadRuntimeServices(const std::filesystem::path& root);
void WriteRuntimeService(const std::filesystem::path& root, const RuntimeService& service, bool replace);
void RemoveRuntimeService(const std::filesystem::path& root, const std::wstring& name);
bool RuntimeServiceRunning(const std::wstring& runtime_alias, const std::wstring& name);

class RuntimeServices {
public:
    RuntimeServices(std::filesystem::path root, std::wstring alias);
    ~RuntimeServices();
    RuntimeServices(const RuntimeServices&) = delete;
    RuntimeServices& operator=(const RuntimeServices&) = delete;
    bool Refresh();

private:
    struct State;
    State* state_;
};

} // namespace winand::ipc
