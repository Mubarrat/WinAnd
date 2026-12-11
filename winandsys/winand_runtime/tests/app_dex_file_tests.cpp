#include "app_dex_file.h"

#include "libc/errno.h"
#include "libc/unistd.h"

#include <Windows.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

void Require(bool condition) {
    if (!condition) std::abort();
}

std::wstring GuestPath(const std::filesystem::path& path) {
    auto value = std::filesystem::absolute(path).generic_wstring();
    Require(value.size() >= 3 && value[1] == L':' && value[2] == L'/');
    wchar_t drive = value[0];
    if (drive >= L'A' && drive <= L'Z') drive += L'a' - L'A';
    return L"/mnt/" + std::wstring(1, drive) + value.substr(2);
}

} // namespace

int main() {
    wchar_t temporary_directory[MAX_PATH]{};
    const DWORD directory_length = ::GetTempPathW(MAX_PATH, temporary_directory);
    Require(directory_length && directory_length < MAX_PATH);
    wchar_t temporary_file[MAX_PATH]{};
    Require(::GetTempFileNameW(temporary_directory, L"wad", 0, temporary_file) != 0);
    const std::filesystem::path path(temporary_file);
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << "dex source";
        Require(output.good());
    }

    winand::runtime::MarkDexSourceReadOnly(path);
    const auto attributes = ::GetFileAttributesW(path.c_str());
    Require(attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_READONLY));
    const auto guest_path = GuestPath(path);
    errno = 0;
    Require(access(std::string(guest_path.begin(), guest_path.end()).c_str(), W_OK) == -1);
    Require(errno == EACCES);
    Require(access(std::string(guest_path.begin(), guest_path.end()).c_str(), R_OK) == 0);

    winand::runtime::ClearDexSourceReadOnly(path);
    Require(!(::GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_READONLY));
    Require(access(std::string(guest_path.begin(), guest_path.end()).c_str(), W_OK) == 0);
    Require(::DeleteFileW(path.c_str()));

    const auto root = std::filesystem::path(temporary_directory) / L"winand-app-dex-test";
    const std::string base_bytes = "base-apk-bytes";
    const std::string split_bytes = "split-apk-bytes";
    const auto prepared = winand::runtime::PrepareAppDexSources(root, L"org.example.app",
        {{base_bytes.data(), base_bytes.size()}, {split_bytes.data(), split_bytes.size()}});
    const auto repeated = winand::runtime::PrepareAppDexSources(root, L"org.example.app",
        {{base_bytes.data(), base_bytes.size()}, {split_bytes.data(), split_bytes.size()}});
    Require(prepared.directory == repeated.directory && prepared.files == repeated.files &&
            prepared.files.size() == 2 && prepared.sha256.size() == 2);
    const std::string changed_split = "changed-split-apk-bytes";
    const auto updated = winand::runtime::PrepareAppDexSources(root, L"org.example.app",
        {{base_bytes.data(), base_bytes.size()}, {changed_split.data(), changed_split.size()}});
    Require(updated.directory != prepared.directory && updated.files != prepared.files);
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
}
