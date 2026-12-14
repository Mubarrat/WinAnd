#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace winand::runtime_client {

struct Identity {
    std::wstring canonical_path;
    std::wstring alias_prefix;
};

Identity ResolveIdentity(const std::filesystem::path& runtime_directory);

struct Service {
    std::wstring name;
    std::filesystem::path executable;
    bool enabled{};
    uint64_t revision{};
};

std::wstring NormalizeServiceName(std::wstring name);
std::vector<Service> ReadServices(const std::filesystem::path& root);
void WriteService(const std::filesystem::path& root, const Service& service, bool replace);
void RemoveService(const std::filesystem::path& root, const std::wstring& name);
bool ServiceRunning(const std::wstring& runtime_alias, const std::wstring& name);

// Ensures the versioned broker for a runtime is running. The broker path
// is supplied explicitly; no winandsys binary is required next to the
// caller. The returned value is the broker process id.
uint32_t EnsureBroker(const std::filesystem::path& runtime_directory,
                      const std::filesystem::path& broker_executable);

} // namespace winand::runtime_client
