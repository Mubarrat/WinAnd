#include "libc/vfs/proc.h"
#include "libc/bionic_config.h"
#include "libc/vfs/mapping.h"

#include <Windows.h>
#include <bcrypt.h>
#include <Shellapi.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstdint>
#include <cwchar>
#include <memory>

namespace bionic::vfs {
namespace {

std::string_view process_entry(std::string_view path) {
    const auto exposure = bionic::exposure_config();
    if (exposure.process_visibility == 2) return {}; // hidden
    path.remove_prefix(6); // "/proc/"
    const auto slash = path.find('/');
    if (slash == path.npos) return {};
    const auto process = path.substr(0, slash);
    if (process != "self") {
        DWORD pid = 0;
        const auto result = std::from_chars(process.data(), process.data() + process.size(), pid);
        if (result.ec != std::errc{} || result.ptr != process.data() + process.size()) return {};
        // Honest default ("host", 0): any pid the host can name is visible;
        // the snapshot itself only ever describes this process. "guest" (1)
        // additionally requires pid == current (guest runtime) process.
        if (exposure.process_visibility == 1 && pid != GetCurrentProcessId()) return {};
    }
    return path.substr(slash + 1);
}

std::string utf8(const wchar_t* text, int length) {
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, length,
                                           nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string result(bytes, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, length, result.data(),
                             bytes, nullptr, nullptr)) return {};
    return result;
}

std::optional<std::string> command_line() {
    int argc = 0;
    std::unique_ptr<wchar_t*, decltype(&LocalFree)> argv(
        CommandLineToArgvW(GetCommandLineW(), &argc), LocalFree);
    if (!argv) return std::nullopt;
    std::string result;
    for (int i = 0; i < argc; ++i) {
        const wchar_t* arg = argv.get()[i];
        result.append(utf8(arg, static_cast<int>(std::wcslen(arg))));
        result.push_back('\0');
    }
    char gc_mode[4]{};
    const DWORD gc_mode_size = ::GetEnvironmentVariableA(
        "WINAND_ART_GC_MODE", gc_mode, static_cast<DWORD>(std::size(gc_mode)));
    if ((gc_mode_size == 2 && std::string_view(gc_mode, gc_mode_size) == "CC") ||
        (gc_mode_size == 3 && std::string_view(gc_mode, gc_mode_size) == "CMC")) {
        result += "-Xgc:";
        result.append(gc_mode, gc_mode_size);
        result.push_back('\0');
    }
    return result;
}

std::string memory_maps() {
    const auto guest_regions = mapping_regions();
    size_t region_index = 0;
    std::string result;
    uintptr_t address = 0;
    MEMORY_BASIC_INFORMATION info{};
    while (VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)) != 0) {
        const auto start = reinterpret_cast<uintptr_t>(info.BaseAddress);
        const auto end = start + info.RegionSize;
        if (end <= address) break;
        address = end;
        if (info.State != MEM_COMMIT) continue;
        const DWORD protection = info.Protect & 0xff;
        const bool guarded = (info.Protect & PAGE_GUARD) != 0;
        const bool readable = protection == PAGE_READONLY || protection == PAGE_READWRITE ||
                              protection == PAGE_WRITECOPY || protection == PAGE_EXECUTE_READ ||
                              protection == PAGE_EXECUTE_READWRITE ||
                              protection == PAGE_EXECUTE_WRITECOPY;
        const bool writable = protection == PAGE_READWRITE || protection == PAGE_WRITECOPY ||
                              protection == PAGE_EXECUTE_READWRITE ||
                              protection == PAGE_EXECUTE_WRITECOPY;
        const bool executable = protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
                                protection == PAGE_EXECUTE_READWRITE ||
                                protection == PAGE_EXECUTE_WRITECOPY;
        const bool native_shared = info.Type == MEM_MAPPED && protection != PAGE_WRITECOPY &&
                                   protection != PAGE_EXECUTE_WRITECOPY;
        for (uintptr_t cursor = start; cursor < end;) {
            while (region_index < guest_regions.size() && guest_regions[region_index].end <= cursor) {
                ++region_index;
            }
            const auto* region = region_index == guest_regions.size() ? nullptr :
                                 &guest_regions[region_index];
            const bool tracked = region && cursor >= region->start;
            const auto next = region ? (std::min)(end, tracked ? region->end : region->start) : end;
            const auto device = tracked ? region->device : 0;
            const auto major = ((device >> 8) & 0xfff) | ((device >> 32) & ~uint64_t{0xfff});
            const auto minor = (device & 0xff) | ((device >> 12) & ~uint64_t{0xff});
            const auto offset = tracked && !region->path.empty() && !region->path.starts_with("[anon:") ?
                                region->offset + cursor - region->start : 0;
            char line[192];
            const int length = std::snprintf(line, sizeof(line),
                "%08llx-%08llx %c%c%c%c %08llx %02llx:%02llx %llu",
                static_cast<unsigned long long>(cursor), static_cast<unsigned long long>(next),
                readable && !guarded ? 'r' : '-', writable && !guarded ? 'w' : '-',
                executable && !guarded ? 'x' : '-', (tracked ? region->shared : native_shared) ? 's' : 'p',
                static_cast<unsigned long long>(offset), static_cast<unsigned long long>(major),
                static_cast<unsigned long long>(minor),
                static_cast<unsigned long long>(tracked ? region->inode : 0));
            result.append(line, static_cast<size_t>(length));
            if (tracked && !region->path.empty()) {
                result.push_back(' ');
                for (char ch : region->path) {
                    if (ch == '\n') result.append("\\012");
                    else result.push_back(ch);
                }
            }
            result.push_back('\n');
            cursor = next;
        }
    }
    return result;
}

std::string cpu_info() {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const DWORD count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    std::string result;
    for (DWORD cpu = 0; cpu < (count ? count : info.dwNumberOfProcessors); ++cpu) {
        result.append("processor\t: " + std::to_string(cpu) + "\n\n");
    }
    return result;
}

} // namespace

std::optional<std::string> proc_executable(std::string_view path) {
    if (!path.starts_with("/proc/") || process_entry(path) != "exe") return std::nullopt;
    wchar_t path_buffer[32768];
    const DWORD length = GetModuleFileNameW(nullptr, path_buffer, 32768);
    if (length == 0 || length >= 32768) return std::nullopt;
    auto target = utf8(path_buffer, static_cast<int>(length));
    if (target.starts_with(R"(\\?\)")) target.erase(0, 4);
    if (target.size() >= 3 && target[1] == ':' && target[2] == '\\') {
        char drive = target[0];
        if (drive >= 'A' && drive <= 'Z') drive += 'a' - 'A';
        target = std::string("/mnt/") + drive + target.substr(2);
        for (auto& ch : target) if (ch == '\\') ch = '/';
    }
    if (target.empty()) return std::nullopt;
    return target;
}

std::optional<std::string> proc_snapshot(std::string_view path) {
    if (!path.starts_with("/proc/")) return std::nullopt;
    if (path == "/proc/sys/kernel/random/boot_id") {
        // Each WinAnd process hosts a separate guest runtime.
        static const auto boot_id = []() -> std::optional<std::string> {
            std::array<unsigned char, 16> bytes{};
            if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                                BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
                return std::nullopt;
            bytes[6] = (bytes[6] & 0x0f) | 0x40;
            bytes[8] = (bytes[8] & 0x3f) | 0x80;
            constexpr char hex[] = "0123456789abcdef";
            std::string result;
            result.reserve(37);
            for (size_t i = 0; i < bytes.size(); ++i) {
                if (i == 4 || i == 6 || i == 8 || i == 10) result += '-';
                result += hex[bytes[i] >> 4];
                result += hex[bytes[i] & 15];
            }
            result += '\n';
            return result;
        }();
        return boot_id;
    }
    if (path == "/proc/cpuinfo") return cpu_info();
    if (path == "/proc/meminfo") {
        MEMORYSTATUSEX info{};
        info.dwLength = sizeof(info);
        if (!GlobalMemoryStatusEx(&info)) return std::nullopt;
        return "MemTotal:       " + std::to_string(info.ullTotalPhys / 1024) +
               " kB\nMemAvailable:   " + std::to_string(info.ullAvailPhys / 1024) + " kB\n";
    }
    const auto entry = process_entry(path);
    if (entry == "maps") return memory_maps();
    if (entry == "cmdline") return command_line();
    return std::nullopt;
}

} // namespace bionic::vfs
