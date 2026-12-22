#include "android_engine.h"
#include "art_vm_startup.h"
#include "art_software_renderer.h"
#include "art_input_dispatcher.h"
#include "angle_egl_bridge.h"
#include "art_guest_symbol_resolver.h"
#include "art_runtime_properties.h"
#include "art_guest_paths.h"
#include "app_config.h"
#include <app_config.h>
#include "bionic_config.h"
#include "app_dex_file.h"
#include "app_oat_inputs.h"
#include "app_oat_cache.h"
#include "guest_process_start.h"

#include "elf_bundle.h"
#include "elf_image.h"
#include "guest_fips.h"
#include "prepared_syscall_plan.h"
#include "prepared_tls_plan.h"
#include "guest_execution_admission.h"
#include "encoding.h"
#include "package_file.h"
#include "config.h"
#include "json.h"
#include "libdl/dlfcn.h"
#include "libc/android/dlext.h"
#include "libc/sys/system_properties.h"
#include "libc/sys/mman.h"
#include "libc/stdlib.h"
#include "libc/tls.h"
#include "winand/guest_code_translator.h"
#include "winand/guest_segment_base_thunk.h"
#include "winand/desktop_transport.hpp"
#include "winand/dl_backend.h"
#include "winand/runtime_namespace.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bcrypt.h>
#include <d3d11.h>
#include <chrono>
#include <exception>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <functional>
#include <future>
#include <optional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>
#include <windows.h>
#include <winver.h>

namespace {

constexpr bool kStockArtSupportsCompiledAppOat = false;
constexpr size_t kMaximumElfWorkers = 64;

size_t ActiveLogicalProcessorCount() noexcept {
    const auto active = ::GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (active) return static_cast<size_t>(active);
    return static_cast<size_t>((std::max)(1u, std::thread::hardware_concurrency()));
}

void RecordDiagnostic(std::wstring event, std::wstring stage, std::wstring severity,
                      std::wstring message, std::wstring module = {}, std::wstring symbol = {}) noexcept {
    try {
        SYSTEMTIME utc{};
        ::GetSystemTime(&utc);
        wchar_t timestamp[32]{};
        swprintf_s(timestamp, L"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
                   utc.wYear, utc.wMonth, utc.wDay, utc.wHour, utc.wMinute, utc.wSecond, utc.wMilliseconds);
        using winand::Value;
        Value::Object fields{{L"protocolVersion", Value{1.0}}, {L"timestamp", Value{std::wstring(timestamp)}},
            {L"event", Value{std::move(event)}}, {L"stage", Value{std::move(stage)}},
            {L"severity", Value{std::move(severity)}}, {L"message", Value{std::move(message)}},
            {L"processId", Value{static_cast<double>(::GetCurrentProcessId())}},
            {L"threadId", Value{static_cast<double>(::GetCurrentThreadId())}}};
        if (!module.empty()) fields.emplace(L"module", Value{std::move(module)});
        if (!symbol.empty()) fields.emplace(L"symbol", Value{std::move(symbol)});
        auto line = "WINAND_DIAGNOSTIC " + winand::encode_text(Value{std::move(fields)}.serialize(0),
                                                             winand::Encoding::Utf8) + "\n";
        std::fputs(line.c_str(), stderr);
        std::fflush(stderr);
    } catch (...) {
        // Diagnostics must not interrupt Android startup.
    }
}

// Publishes the per-app bionic exposure controls (honest-by-default; each
// key selectively hides part of the host) as WINAND_BIONIC_* variables for
// libbionic-win. Restores previous values on destruction.
struct ScopedBionicEnvironment {
    std::vector<std::pair<std::wstring, std::optional<std::wstring>>> previous;

    void Publish(const winand::Value& app_config) {
        std::wstring parse_error;
        auto config = winand::parse_bionic_config(app_config, &parse_error);
        if (!config) return;
        // Legacy fs.mounts entries join fileMapping (bionic wins on overlap).
        if (const auto* mounts = app_config.lookup({L"fs", L"mounts"})) {
            if (const auto* object = std::get_if<winand::Value::Object>(&mounts->data)) {
                for (const auto& [guest, host] : *object)
                    if (const auto* text = std::get_if<std::wstring>(&host.data))
                        config->file_mapping.emplace(guest, *text);
            }
        }
        if (config->file_mapping.empty() && !config->mount_mnt_drives && !config->process_visibility &&
            !config->uid && !config->gid && !config->hostname && !config->uname_release &&
            !config->allow_exec && !config->allow_fork && !config->network_allow_loopback &&
            !config->network_allow_lan && config->environment.empty())
            return;
        Save(L"WINAND_BIONIC_MOUNT_MNT"); Save(L"WINAND_BIONIC_PROC_VISIBILITY");
        Save(L"WINAND_BIONIC_UID"); Save(L"WINAND_BIONIC_GID");
        Save(L"WINAND_BIONIC_HOSTNAME"); Save(L"WINAND_BIONIC_UNAME_RELEASE");
        Save(L"WINAND_BIONIC_ALLOW_EXEC"); Save(L"WINAND_BIONIC_ALLOW_FORK");
        Save(L"WINAND_BIONIC_NET_LOOPBACK"); Save(L"WINAND_BIONIC_NET_LAN");
        Save(L"WINAND_BIONIC_MAP_COUNT"); Save(L"WINAND_BIONIC_ENV_COUNT");
        for (const auto& [name, value] : winand::bionic_config_environment(*config)) {
            Save(name);
            ::SetEnvironmentVariableW(name.c_str(), value.c_str());
        }
    }

    void Save(const std::wstring& name) {
        for (const auto& [saved, _] : previous)
            if (saved == name) return;
        const DWORD required = ::GetEnvironmentVariableW(name.c_str(), nullptr, 0);
        std::optional<std::wstring> value;
        if (required) {
            std::wstring buffer(required, L'\0');
            const DWORD copied = ::GetEnvironmentVariableW(name.c_str(), buffer.data(), required);
            if (copied && copied < required) {
                buffer.resize(copied);
                value = std::move(buffer);
            }
        }
        previous.emplace_back(name, std::move(value));
    }

    ~ScopedBionicEnvironment() {
        for (const auto& [name, value] : previous)
            ::SetEnvironmentVariableW(name.c_str(), value ? value->c_str() : nullptr);
    }
};

std::filesystem::path ExplicitAppConfig() {
    const DWORD required = ::GetEnvironmentVariableW(L"WINAND_APP_CONFIG", nullptr, 0);
    if (!required) {
        if (::GetLastError() == ERROR_ENVVAR_NOT_FOUND) return {};
        throw std::runtime_error("Cannot inspect WINAND_APP_CONFIG");
    }
    std::wstring value(required, L'\0');
    const DWORD copied = ::GetEnvironmentVariableW(L"WINAND_APP_CONFIG", value.data(), required);
    if (!copied || copied >= required)
        throw std::runtime_error("Cannot read WINAND_APP_CONFIG");
    value.resize(copied);
    return std::filesystem::path(std::move(value));
}

std::uint64_t SoftwareFrameFingerprint(const winand::runtime::SoftwareFrame& frame) noexcept {
    constexpr std::uint64_t offset = UINT64_C(14695981039346656037);
    constexpr std::uint64_t prime = UINT64_C(1099511628211);
    auto fingerprint = offset;
    const auto* bytes = reinterpret_cast<const unsigned char*>(frame.pixels);
    for (std::uint64_t index = 0; bytes && index < frame.byte_count; ++index) {
        fingerprint ^= bytes[index];
        fingerprint *= prime;
    }
    return fingerprint;
}

const wchar_t bridge_module_anchor = L'\0';

struct TranslationSites {
    std::vector<uint64_t> gs;
    std::vector<uint64_t> syscalls;
    std::vector<uint64_t> fs;
};

using PlanClock = std::chrono::steady_clock;

struct PlanTimings {
    PlanClock::duration open{}, parse{}, hash{};
};

thread_local PlanTimings* plan_timings = nullptr;

struct PlanTimingScope {
    PlanTimings timings;
    PlanClock::time_point started;
    PlanTimings* previous;
    explicit PlanTimingScope(bool enabled)
        : started(enabled ? PlanClock::now() : PlanClock::time_point{}),
          previous(std::exchange(plan_timings, enabled ? &timings : nullptr)) {}
    ~PlanTimingScope() { plan_timings = previous; }
};

class MappedPlan {
public:
    explicit MappedPlan(const std::filesystem::path& path)
        : started_(plan_timings ? PlanClock::now() : PlanClock::time_point{}), file_(path) {
        if (plan_timings) plan_timings->open += PlanClock::now() - started_;
    }

    std::span<const char> bytes() const { return file_.bytes(); }

private:
    PlanClock::time_point started_;
    winand::PackageFile file_;
};

std::wstring TranslationDigest(std::span<const char> image) {
    if (image.size() > UINT32_MAX)
        throw std::runtime_error("ELF exceeds the guest translation hash size limit");
    const auto start = plan_timings ? PlanClock::now() : PlanClock::time_point{};
    unsigned char hash[32];
    const auto status = BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
        reinterpret_cast<unsigned char*>(const_cast<char*>(image.data())),
        static_cast<ULONG>(image.size()), hash, sizeof(hash));
    if (plan_timings) plan_timings->hash += PlanClock::now() - start;
    if (status < 0) throw std::runtime_error("Cannot hash ELF for guest translation plan");
    constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring actual;
    for (const auto byte : hash) {
        actual += hex[byte >> 4];
        actual += hex[byte & 15];
    }
    return actual;
}

uint64_t ReadImageField(std::span<const char> image, size_t offset, size_t width) {
    if (offset > image.size() || width > image.size() - offset || width > 8)
        throw std::runtime_error("Truncated ELF program header");
    uint64_t value = 0;
    for (size_t i = 0; i < width; ++i)
        value |= uint64_t(static_cast<unsigned char>(image[offset + i])) << (i * 8);
    return value;
}

void ValidatePreparedControlFlowSites(
        std::span<const char> image,
        std::span<const winand::runtime::PreparedControlFlowSite> sites) {
    if (sites.empty()) return;
    if (image.size() < 64 ||
        static_cast<unsigned char>(image[0]) != 0x7f || image[1] != 'E' ||
        image[2] != 'L' || image[3] != 'F' ||
        static_cast<unsigned char>(image[4]) != 2 ||
        static_cast<unsigned char>(image[5]) != 1 ||
        ReadImageField(image, 18, 2) != 62)
        throw std::runtime_error("Prepared control-flow validation requires an ELF64 little-endian x86-64 image");

    const auto table_offset = ReadImageField(image, 32, 8);
    const auto entry_size = ReadImageField(image, 54, 2);
    const auto entry_count = ReadImageField(image, 56, 2);
    if (entry_size != 56 || table_offset > image.size() ||
        entry_count > (image.size() - table_offset) / entry_size)
        throw std::runtime_error("Invalid ELF program-header table for prepared control flow");

    struct ExecutableSegment {
        uint64_t address;
        uint64_t file_offset;
        uint64_t file_size;
    };
    std::vector<ExecutableSegment> executable_segments;
    executable_segments.reserve(static_cast<size_t>(entry_count));
    for (uint64_t index = 0; index < entry_count; ++index) {
        const auto header = static_cast<size_t>(table_offset + index * entry_size);
        if (ReadImageField(image, header, 4) != 1 ||
            (ReadImageField(image, header + 4, 4) & 1) == 0)
            continue;
        const auto file_offset = ReadImageField(image, header + 8, 8);
        const auto address = ReadImageField(image, header + 16, 8);
        const auto file_size = ReadImageField(image, header + 32, 8);
        if (file_offset > image.size() || file_size > image.size() - file_offset ||
            file_size > UINT64_MAX - address)
            throw std::runtime_error("Invalid executable ELF segment for prepared control flow");
        executable_segments.push_back({address, file_offset, file_size});
    }

    for (const auto& site : sites) {
        const ExecutableSegment* owner = nullptr;
        for (const auto& segment : executable_segments) {
            if (site.address >= segment.address &&
                site.address - segment.address <= segment.file_size &&
                site.instruction_size <= segment.file_size -
                    (site.address - segment.address)) {
                owner = &segment;
                break;
            }
        }
        if (!owner)
            throw std::runtime_error("Prepared control-flow site is outside executable ELF file bytes");
        const auto file_offset = owner->file_offset + (site.address - owner->address);
        if (file_offset > image.size() ||
            site.instruction_size > image.size() - file_offset ||
            std::memcmp(image.data() + static_cast<size_t>(file_offset),
                site.original.data(), site.instruction_size) != 0)
            throw std::runtime_error("Prepared control-flow bytes do not match the original ELF");

        const auto* bytes = reinterpret_cast<const uint8_t*>(site.original.data());
        const auto decoded = winand::guest::DecodeGuestInstruction(
            std::span<const uint8_t>(bytes, site.instruction_size), site.address);
        winand::guest::GuestInstructionSemantics semantics{};
        std::string error;
        if (decoded.length != site.instruction_size ||
            !winand::guest::ClassifyGuestInstruction(decoded, semantics, error) ||
            semantics.kind != winand::guest::GuestInstructionKind::control_flow)
            throw std::runtime_error("Prepared control-flow record does not decode as its declared instruction");

        const auto expected_kind = [&] {
            switch (site.kind) {
                case winand::runtime::PreparedControlFlowKind::call:
                    return winand::guest::GuestControlFlowKind::call;
                case winand::runtime::PreparedControlFlowKind::indirect_jump:
                    return winand::guest::GuestControlFlowKind::indirect_jump;
                case winand::runtime::PreparedControlFlowKind::return_from_call:
                    return winand::guest::GuestControlFlowKind::return_from_call;
                case winand::runtime::PreparedControlFlowKind::direct_jump:
                    return winand::guest::GuestControlFlowKind::direct_jump;
                case winand::runtime::PreparedControlFlowKind::conditional_branch:
                    return winand::guest::GuestControlFlowKind::conditional_branch;
                case winand::runtime::PreparedControlFlowKind::loop_branch:
                    return winand::guest::GuestControlFlowKind::loop_branch;
            }
            throw std::runtime_error("Unknown prepared control-flow kind");
        }();
        uint8_t expected_flags = 0;
        for (const auto& access : decoded.segment_accesses) {
            if (access.segment == winand::guest::SegmentRegister::fs)
                expected_flags |= winand::runtime::PreparedControlFlowSite::kFsOverrideFlag;
            else if (access.segment == winand::guest::SegmentRegister::gs)
                expected_flags |= winand::runtime::PreparedControlFlowSite::kGsOverrideFlag;
        }
        if (decoded.indirect_control_flow_operand &&
            decoded.indirect_control_flow_operand->segment_override) {
            expected_flags |= *decoded.indirect_control_flow_operand->segment_override ==
                winand::guest::SegmentRegister::fs
                    ? winand::runtime::PreparedControlFlowSite::kFsOverrideFlag
                    : winand::runtime::PreparedControlFlowSite::kGsOverrideFlag;
        }
        if (semantics.control_flow != expected_kind || site.flags != expected_flags)
            throw std::runtime_error("Prepared control-flow kind or segment metadata disagrees with decoded bytes");
    }
}

uint64_t MappedImageEnd(std::span<const char> image) {
    const auto offset = ReadImageField(image, 32, 8);
    const auto stride = ReadImageField(image, 54, 2);
    const auto count = ReadImageField(image, 56, 2);
    if (stride != 56 || offset > image.size() || count > (image.size() - offset) / stride)
        throw std::runtime_error("Invalid ELF program headers");
    uint64_t end = 0;
    for (uint64_t i = 0; i < count; ++i) {
        const auto header = static_cast<size_t>(offset + i * stride);
        if (ReadImageField(image, header, 4) != 1) continue;
        const auto address = ReadImageField(image, header + 16, 8);
        const auto size = ReadImageField(image, header + 40, 8);
        if (size > UINT64_MAX - address)
            throw std::runtime_error("ELF load segment address overflow");
        end = (std::max)(end, address + size);
    }
    if (end > UINT64_MAX - 4095)
        throw std::runtime_error("ELF mapped image extent overflow");
    return (end + 4095) & ~uint64_t{4095};
}

struct OriginalElf {
    std::span<const char> bytes;
    mutable std::optional<std::wstring> digest;

    const std::wstring& Digest() const {
        if (!digest) digest = TranslationDigest(bytes);
        return *digest;
    }
};

std::optional<winand::runtime::PackedTlsPlan> ReadPackedTls(
    const std::filesystem::path& path, const OriginalElf& original,
    std::vector<char>& packed_plan_bytes) {
    auto sidecar = [&](const wchar_t* suffix) {
        auto result = path;
        result += suffix;
        return result;
    };
    const auto binary = sidecar(L".winand-tls.bin");
    if (!std::filesystem::exists(binary)) return {};
    const MappedPlan file(binary);
    packed_plan_bytes.assign(file.bytes().begin(), file.bytes().end());
    const auto parse_started = plan_timings ? PlanClock::now() : PlanClock::time_point{};
    const auto hash_before = plan_timings ? plan_timings->hash : PlanClock::duration{};
    auto executable = sidecar(L".winand-syscalls.elf");
    std::optional<MappedPlan> translated;
    if (std::filesystem::exists(executable)) translated.emplace(executable);
    auto result = winand::runtime::ParsePackedTlsPlan(
        file.bytes(), original.bytes,
        translated ? std::optional<std::span<const char>>(translated->bytes()) : std::nullopt,
        plan_timings ? &plan_timings->hash : nullptr);
    if (!result.validation.IsExecutionAdmissible())
        throw std::runtime_error(
            "Guest ELF preparation lacks WATLS007 source-bound executable coverage; rerun native preparation");
    ValidatePreparedControlFlowSites(original.bytes, result.control_flow_sites);
    if (plan_timings) {
        const auto elapsed = PlanClock::now() - parse_started;
        const auto hashed = plan_timings->hash - hash_before;
        if (elapsed >= hashed) plan_timings->parse += elapsed - hashed;
    }
    return result;
}

winand::elf::Image::SyscallEncoding ReadPreparedSyscalls(
    const std::filesystem::path& path, const OriginalElf& source,
    std::optional<winand::PackageFile>& prepared, std::span<const char>& executable,
    std::vector<uint64_t>& sites, std::vector<winand::elf::Image::FusedSyscallSite>& fused,
    std::vector<char>& syscall_plan_bytes,
    std::optional<std::span<const char>>& translated_syscall_image) {
    auto plan_path = path;
    plan_path += L".winand-syscalls.bin";
    auto image_path = path;
    image_path += L".winand-syscalls.elf";
    if (!std::filesystem::exists(plan_path)) {
        if (std::filesystem::exists(image_path))
            throw std::runtime_error("Prepared guest syscall image has no binary plan");
        throw std::runtime_error(
            "Guest ELF has no syscall coverage plan; rerun native preparation");
    }
    const MappedPlan plan(plan_path);
    syscall_plan_bytes.assign(plan.bytes().begin(), plan.bytes().end());
    if (std::filesystem::exists(image_path)) prepared.emplace(image_path);
    translated_syscall_image = prepared
        ? std::optional<std::span<const char>>(prepared->bytes()) : std::nullopt;
    winand::runtime::PreparedSyscallPlan parsed;
    try {
        parsed = winand::runtime::ParsePreparedSyscallPlan(
            plan.bytes(), source.bytes, translated_syscall_image, sites);
    } catch (const std::exception& failure) {
        throw std::runtime_error(
            "Prepared syscall artifacts for '" +
            winand::encode_text(path.wstring(), winand::Encoding::Utf8) +
            "' failed validation: " + failure.what());
    }
    executable = prepared ? prepared->bytes() : source.bytes;
    sites = std::move(parsed.sites);
    fused = std::move(parsed.fused_sites);
    winand::runtime::ValidatePreparedSyscallRecords(source.bytes, sites, fused);
    return parsed.encoding;
}

std::vector<char> ReadPreparedFips(const std::filesystem::path& path,
    const OriginalElf& source_elf, std::span<const char> executable,
    const TranslationSites& sites, const std::vector<winand::elf::Image::PreparedTlsPatch>& tls,
    std::span<const winand::elf::Image::FusedSyscallSite> fused,
    winand::elf::Image::SyscallEncoding encoding, bool& syscall_direct) {
    auto manifest_path = path;
    manifest_path += L".winand-fips.bin";
    if (!std::filesystem::exists(manifest_path)) return {};
    const MappedPlan file(manifest_path);
    const auto bytes = file.bytes();
    constexpr size_t legacy_plan_size = 8 + 4 + 4 + 32 + 8 * 5 + 32 * 2;
    constexpr size_t plan_size = legacy_plan_size + 32;
    const bool legacy = bytes.size() == legacy_plan_size && std::memcmp(bytes.data(), "WAFIPS01", 8) == 0;
    const bool current = bytes.size() == plan_size && std::memcmp(bytes.data(), "WAFIPS02", 8) == 0;
    if (!legacy && !current)
        throw std::runtime_error("Invalid packed BoringCrypto integrity plan");
    uint32_t version{}, flags{};
    std::memcpy(&version, bytes.data() + 8, sizeof(version));
    std::memcpy(&flags, bytes.data() + 12, sizeof(flags));
    constexpr size_t source_hash_offset = 16, symbols_offset = 48;
    constexpr size_t original_digest_offset = 88, translated_digest_offset = 120;
    const auto hash_at = [&](size_t offset) {
        constexpr wchar_t digits[] = L"0123456789abcdef";
        std::wstring result;
        result.reserve(64);
        for (const unsigned char byte : bytes.subspan(offset, 32)) {
            result += digits[byte >> 4];
            result += digits[byte & 15];
        }
        return result;
    };
    if (version != (legacy ? 1u : 2u) || (flags & ~1u) || source_elf.Digest() != hash_at(source_hash_offset) ||
        (encoding != winand::elf::Image::SyscallEncoding::prepared &&
         !(encoding == winand::elf::Image::SyscallEncoding::original && sites.syscalls.empty())) ||
        tls.size() != sites.gs.size() + sites.fs.size())
        throw std::runtime_error("Invalid prepared BoringCrypto integrity manifest");
    std::array<uint64_t, 5> symbols{};
    std::memcpy(symbols.data(), bytes.data() + symbols_offset, sizeof(symbols));
    if (symbols[0] >= symbols[1] || symbols[2] >= 256 * 1024 * 1024 ||
        ((flags & 1u) ? symbols[3] >= symbols[4] : (symbols[3] != 0 || symbols[4] != 0)))
        throw std::runtime_error("Incomplete BoringCrypto symbol layout");
    winand::elf::FipsLayout layout{symbols[0], symbols[1], symbols[2], {}};
    if (flags & 1u) layout.rodata = std::pair{symbols[3], symbols[4]};
    winand::elf::FipsDigest original_digest{}, translated_digest{};
    std::memcpy(original_digest.data(), bytes.data() + original_digest_offset, original_digest.size());
    std::memcpy(translated_digest.data(), bytes.data() + translated_digest_offset,
                translated_digest.size());
    if (legacy && !fused.empty()) syscall_direct = false;
    std::vector<char> direct_executable;
    if (syscall_direct) {
        const auto end = MappedImageEnd(source_elf.bytes);
        if (tls.size() > (UINT64_MAX - end) / winand::guest::kGuestTlsThunkStride)
            throw std::runtime_error("Guest TLS thunk area overflows ELF");
        const auto syscall_area = end + tls.size() * winand::guest::kGuestTlsThunkStride;
        direct_executable = winand::elf::ProjectFusedSyscallCalls(
            source_elf.bytes, executable, fused, syscall_area);
    } else direct_executable.assign(executable.begin(), executable.end());
    auto rebased = winand::elf::RebaseFipsImage(source_elf.bytes, direct_executable, layout, tls,
        original_digest, translated_digest, winand::elf::BoringCryptoHmac);
    const auto expected = winand::elf::FipsFileRange(source_elf.bytes, layout.expected, original_digest.size());
    std::vector<char> result(executable.begin(), executable.end());
    std::memcpy(result.data() + expected.offset, rebased.data() + expected.offset, original_digest.size());
    return result;
}

std::filesystem::path BridgeDirectory() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, &bridge_module_anchor, &module))
        throw std::runtime_error("Cannot locate the ART bridge DLL");
    wchar_t path[32768];
    const DWORD length = GetModuleFileNameW(module, path, 32768);
    if (!length || length >= 32768)
        throw std::runtime_error("Cannot read the ART bridge DLL path");
    return std::filesystem::path(std::wstring_view(path, length)).parent_path();
}

bool ProvidedByBionic(std::string_view name) {
    return name == "libc.so" || name == "libm.so" || name == "libdl.so" || name == "libdl_android.so" ||
           name == "libstatspull.so" || name == "libstatssocket.so";
}

void SeedBuildProperties(const std::filesystem::path& system) {
    // Android init normally publishes these from partition properties.
    // Advertise the ABIs this host can execute.
    winand_property_seed("ro.product.cpu.abilist", "x86_64");
    winand_property_seed("ro.product.cpu.abilist32", "");
    winand_property_seed("ro.product.cpu.abilist64", "x86_64");
    const auto path = system / L"build.prop";
    if (!std::filesystem::is_regular_file(path)) return;
    const winand::PackageFile file(path);
    std::string_view rest(file.bytes().data(), file.bytes().size());
    while (!rest.empty()) {
        const auto newline = rest.find('\n');
        auto line = rest.substr(0, newline);
        rest = newline == rest.npos ? std::string_view{} : rest.substr(newline + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        const auto separator = line.find('=');
        if (line.empty() || line.front() == '#' || separator == line.npos ||
            line.find('\0') != line.npos) continue;
        const std::string name(line.substr(0, separator));
        const std::string value(line.substr(separator + 1));
        winand_property_seed(name.c_str(), value.c_str());
    }
}

std::filesystem::path AppDataDirectory(std::wstring_view package_id) {
    if (package_id.empty() || package_id.size() > 255 || package_id.front() == L'.' ||
        package_id.back() == L'.')
        throw std::runtime_error("Invalid package ID for the Android app data directory");
    bool previous_dot = false;
    for (const wchar_t value : package_id) {
        const bool dot = value == L'.';
        if (!dot && !((value >= L'a' && value <= L'z') || (value >= L'A' && value <= L'Z') ||
                      (value >= L'0' && value <= L'9') || value == L'_'))
            throw std::runtime_error("Invalid package ID for the Android app data directory");
        if (dot && previous_dot)
            throw std::runtime_error("Invalid package ID for the Android app data directory");
        previous_dot = dot;
    }

    auto read_environment = [](const wchar_t* name) {
        const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
        if (!required || required > 32768) return std::wstring{};
        std::wstring value(required, L'\0');
        const DWORD length = GetEnvironmentVariableW(name, value.data(), required);
        if (!length || length >= required) return std::wstring{};
        value.resize(length);
        return value;
    };
    auto root = read_environment(L"WINAND_DATA");
    if (root.empty()) {
        auto local = read_environment(L"LOCALAPPDATA");
        if (!local.empty()) root = (std::filesystem::path(local) / L"WinAnd" / L"data").wstring();
    }
    if (root.empty()) {
        throw std::runtime_error(
            "Cannot resolve Android app data: set WINAND_DATA or LOCALAPPDATA so the "
            "runtime and Bionic VFS use the same data mount");
    }
    return std::filesystem::path(root) / std::wstring(package_id);
}

std::filesystem::path WinAndDataRoot() {
    const DWORD required = GetEnvironmentVariableW(L"WINAND_DATA", nullptr, 0);
    if (required && required <= 32768) {
        std::wstring value(required, L'\0');
        const DWORD length = GetEnvironmentVariableW(L"WINAND_DATA", value.data(), required);
        if (length && length < required) {
            value.resize(length);
            return std::filesystem::path(value);
        }
    }
    const DWORD local_required = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (!local_required || local_required > 32768) return {};
    std::wstring local(local_required, L'\0');
    const DWORD local_length = GetEnvironmentVariableW(
        L"LOCALAPPDATA", local.data(), local_required);
    if (!local_length || local_length >= local_required) return {};
    local.resize(local_length);
    return std::filesystem::path(local) / L"WinAnd" / L"data";
}

struct GuestAndroidLogMessage {
    std::size_t struct_size;
    std::int32_t buffer_id;
    std::int32_t priority;
    const char* tag;
    const char* file;
    std::uint32_t line;
    const char* message;
};

void __attribute__((sysv_abi)) AndroidLogToStderr(const GuestAndroidLogMessage* message) {
    if (!message || message->struct_size < sizeof(GuestAndroidLogMessage) || !message->message)
        return;
    std::fprintf(stderr, "[Android %s] %s\n",
        message->tag ? message->tag : "log", message->message);
    std::fflush(stderr);
}

class ArtLibraries {
    struct NamespaceRecord {
        std::string name;
        std::vector<std::filesystem::path> search_paths;
        std::string permitted_paths;
        std::uint64_t type{};
        android_namespace_t* parent{};
        std::map<std::string, android_namespace_t*, std::less<>> links;
    };

    struct Dependency {
        std::string name;
        std::filesystem::path path;
        bool bionic = false;
    };

    struct LoadNode {
        std::filesystem::path path;
        std::shared_ptr<winand::PackageFile> source;
        std::vector<Dependency> dependencies;
        bool uses_bionic = false;
        size_t depth = 0;
        uint64_t file_start = 0;
        uint64_t file_done = 0;
    };

public:
    using MissingImports = std::map<std::string, std::set<std::string>>;

    // Builder-side sink collecting post-load image snapshots at canonical
    // bases. When set, loading is serial (deterministic TLS registration
    // order) and each image is captured before initializers run.
    struct SnapshotSink {
        std::uint64_t canonical_base = winand::elf::kBundleCanonicalBase;
        std::uint64_t cursor = 0;
        std::map<std::filesystem::path, std::uint64_t> canonical_offsets;
        std::map<std::filesystem::path, winand::elf::Image::SnapshotCapture> captures;
        std::map<std::filesystem::path, std::array<unsigned char, 32>> original_hashes;
        std::map<std::filesystem::path, std::string> guest_paths;
        std::map<std::filesystem::path, std::vector<std::string>> dependencies;
        std::map<std::filesystem::path, bool> uses_bionic;
        std::vector<std::filesystem::path> construction_order;
    };

    ArtLibraries(const std::filesystem::path& system, const std::vector<std::filesystem::path>& dirs,
                 const std::filesystem::path& app_root, MissingImports* missing = nullptr,
                 winand::runtime::AngleEglBridge* graphics_bridge = nullptr,
                 bool angle_gpu_provider = false, bool capture_android_logs = false,
                 size_t elf_worker_limit = 64, SnapshotSink* snapshot_sink = nullptr)
        : system_(system), dirs_(dirs), app_roots_(app_root.empty()
              ? std::vector<std::filesystem::path>{}
              : std::vector<std::filesystem::path>{app_root}),
          data_root_(WinAndDataRoot()), missing_(missing), graphics_bridge_(graphics_bridge),
          angle_gpu_provider_(angle_gpu_provider), capture_android_logs_(capture_android_logs),
          elf_worker_limit_(snapshot_sink ? size_t{1}
              : (std::clamp)(elf_worker_limit, size_t{1}, size_t{32})),
          snapshot_sink_(snapshot_sink),
          previous_backend_(winand_set_dl_backend(&backend_)) {
        OpenBundleIfPresent();
    }

    ~ArtLibraries() { winand_set_dl_backend(previous_backend_); }

    void LoadGuestUnwinder() {
        const auto path = Find("libwinand-unwind.so");
        if (!path.empty()) unwinder_ = &Load(path, true);
    }

    // Capture support: when set, eager bundle restore constructs images
    // without running their initializers (app capture only needs them
    // mapped with symbols/TLS registered for dependency resolution).
    void SetSuppressBundleInitializers(bool suppress) {
        suppress_bundle_initializers_ = suppress;
    }

    // Attaches the capture sink after construction (used by app capture,
    // which first restores the generated framework bundle without a sink).
    void SetSnapshotSink(SnapshotSink* sink) { snapshot_sink_ = sink; }

    bool FrameworkBundleRestored() const { return bundle_restored_; }

    // Shared import resolution used by both pristine loading and bundle
    // restore, with the same precedence in both paths.
    void* ResolveGuestSymbol(std::string_view symbol,
                             std::span<const winand::elf::Image* const> dependencies,
                             bool uses_bionic, const std::string& importer_name) {
        if (capture_android_logs_ && symbol == "__android_log_write_log_message")
            return reinterpret_cast<void*>(AndroidLogToStderr);
        if (unwinder_ && symbol.starts_with("_Unwind_")) {
            if (auto* address = unwinder_->FindSymbol(symbol)) return address;
        }
        const bool angle_graphics_importer =
            winand::runtime::ShouldUseAngleProviderForImporter(
                importer_name, angle_gpu_provider_);
        return winand::runtime::ResolveArtGuestSymbol(symbol, dependencies,
            uses_bionic, bionic_, graphics_bridge_, angle_graphics_importer);
    }

    // Opens framework-bundle.bin next to the staged system libraries when
    // present and reserves the canonical guest arena. Any failure leaves
    // bundle_usable_ false and pristine loading proceeds unchanged.
    void OpenBundleIfPresent() {
        if (snapshot_sink_ || missing_) return;
        const auto candidate = system_ / L"framework-bundle.bin";
        std::error_code ec;
        if (!std::filesystem::is_regular_file(candidate, ec)) return;
        std::wstring error;
        if (!bundle_.Open(candidate, error)) {
            std::fprintf(stderr, "[WinAnd bundle] %s; using pristine ELF loading\n",
                winand::encode_text(error, winand::Encoding::Utf8).c_str());
            return;
        }
        const auto& data = bundle_.data();
        if (!data.arena_size ||
            data.canonical_base + data.arena_size < data.canonical_base) {
            std::fprintf(stderr, "[WinAnd bundle] Invalid arena size; using pristine ELF loading\n");
            bundle_.Close();
            return;
        }
        bundle_arena_ = VirtualAlloc(
            reinterpret_cast<void*>(static_cast<std::uintptr_t>(data.canonical_base)),
            static_cast<size_t>(data.arena_size), MEM_RESERVE, PAGE_NOACCESS);
        if (!bundle_arena_ ||
            bundle_arena_ != reinterpret_cast<void*>(
                static_cast<std::uintptr_t>(data.canonical_base))) {
            std::fprintf(stderr, "[WinAnd bundle] Canonical arena unavailable; using pristine ELF loading\n");
            bundle_.Close();
            bundle_arena_ = nullptr;
            return;
        }
        bundle_usable_ = true;
        std::fprintf(stderr, "[WinAnd bundle] framework-bundle.bin opened: %zu images, arena %llu bytes\n",
            data.images.size(),
            static_cast<unsigned long long>(data.arena_size));
        std::fflush(stderr);
    }

    // Locates the WINANDAB app-bundle section in the host executable overlay
    // (written by `winand app build` only when the APK has native libraries)
    // and opens it. Lazy: app roots/host exe are known only after extraction.
    void OpenAppBundleIfPresent() {
        if (app_bundle_tried_ || snapshot_sink_ || missing_ || host_exe_.empty())
            return;
        app_bundle_tried_ = true;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(host_exe_, ec)) return;
        winand::PackageFile exe(host_exe_);
        const auto bytes = exe.bytes();
        // WPK v2 stores the exact WINANDAB payload offset. This avoids
        // scanning and faulting every page of a potentially very large
        // packaged executable merely to locate its app-native bundle.
        const auto indexed_bundle = winand::app_bundle(bytes);
        bool opened = false;
        if (indexed_bundle) {
            std::wstring error;
            opened = app_bundle_.OpenRange(host_exe_, indexed_bundle->offset,
                indexed_bundle->size, error);
            if (!opened) app_bundle_.Close();
        } else if (winand::package_overlay_version(bytes) == 1) {
            // Compatibility for old WPK v1 packages, which have no bundle
            // offset in their footer. Keep this legacy path isolated. A v2
            // footer with offset zero means there is no app bundle; do not scan.
            constexpr std::string_view magic = "WINANDAB";
            for (size_t pos = 0; pos + 16 <= bytes.size(); ++pos) {
                if (std::memcmp(bytes.data() + pos, magic.data(), magic.size()) != 0)
                    continue;
                std::uint64_t payload_size = 0;
                std::memcpy(&payload_size, bytes.data() + pos + 8, sizeof(payload_size));
                if (!payload_size || payload_size > bytes.size() - pos - 16)
                    continue;
                std::wstring error;
                opened = app_bundle_.OpenRange(host_exe_, pos + 16, payload_size, error);
                if (opened) break;
                app_bundle_.Close();
            }
        }
        if (!opened) return;
        const auto& data = app_bundle_.data();
        if (!data.arena_size ||
            data.canonical_base + data.arena_size < data.canonical_base) {
            app_bundle_.Close();
            return;
        }
        app_bundle_arena_ = VirtualAlloc(
            reinterpret_cast<void*>(static_cast<std::uintptr_t>(data.canonical_base)),
            static_cast<size_t>(data.arena_size), MEM_RESERVE, PAGE_NOACCESS);
        if (!app_bundle_arena_ ||
            app_bundle_arena_ != reinterpret_cast<void*>(
                static_cast<std::uintptr_t>(data.canonical_base))) {
            std::fprintf(stderr, "[WinAnd bundle] App arena unavailable; using pristine ELF loading\n");
            app_bundle_.Close();
            app_bundle_arena_ = nullptr;
            return;
        }
        app_bundle_usable_ = true;
        std::fprintf(stderr, "[WinAnd bundle] app bundle opened: %zu images\n",
            data.images.size());
        std::fflush(stderr);
    }

    // Registers alias keys for a restored bundle image: other search-dir
    // paths with the same filename and identical content (hash-equal staged
    // copies) resolve to the same Image instead of a second pristine load.
    // File hashes are cached process-wide (validated by size+mtime):
    // prepare already hashed each staged original, and alias candidates
    // repeat those same physical files under different directory
    // spellings -- rehashing ~140MB of duplicates cost ~1s of startup.
    struct FileHashKey {
        std::filesystem::path canonical;
        std::uint64_t size = 0;
        std::uint64_t mtime = 0;
        bool operator==(const FileHashKey&) const = default;
    };
    struct FileHashKeyHash {
        std::size_t operator()(const FileHashKey& key) const noexcept {
            return std::hash<std::filesystem::path>{}(key.canonical) ^
                   std::hash<std::uint64_t>{}(key.size * 1099511628211ull ^ key.mtime);
        }
    };
    std::unordered_map<FileHashKey, std::array<unsigned char, 32>, FileHashKeyHash>
        file_hash_cache_;
    std::mutex file_hash_cache_mutex_;

    std::optional<std::array<unsigned char, 32>> CachedFileHash(
            const std::filesystem::path& path) {
        std::error_code ec;
        const auto canonical = std::filesystem::weakly_canonical(path, ec);
        if (ec) return std::nullopt;
        const auto size = std::filesystem::file_size(canonical, ec);
        if (ec) return std::nullopt;
        const auto mtime = std::filesystem::last_write_time(canonical, ec)
            .time_since_epoch().count();
        if (ec) return std::nullopt;
        const FileHashKey key{canonical, size, static_cast<std::uint64_t>(mtime)};
        {
            const std::lock_guard lock(file_hash_cache_mutex_);
            if (const auto it = file_hash_cache_.find(key); it != file_hash_cache_.end())
                return it->second;
        }
        winand::PackageFile copy(canonical);
        auto digest = winand::elf::BundleSha256(copy.bytes());
        {
            const std::lock_guard lock(file_hash_cache_mutex_);
            const auto [entry, inserted] = file_hash_cache_.emplace(key, digest);
            if (!inserted) digest = entry->second;
        }
        return digest;
    }

    void RegisterBundleAliases(const winand::elf::BundleImage& entry_image,
                               const std::filesystem::path& canonical_path) {
        const auto canonical = images_.find(canonical_path);
        if (canonical == images_.end()) return;
        for (const auto& dir : dirs_) {
            const auto candidate = dir / entry_image.name;
            if (candidate == canonical_path || images_.contains(candidate)) continue;
            std::error_code ec;
            if (!std::filesystem::is_regular_file(candidate, ec)) continue;
            try {
                if (const auto digest = CachedFileHash(candidate);
                    digest && *digest == entry_image.original_sha256)
                    images_.emplace(candidate, canonical->second);
            } catch (...) {}
        }
    }

    // Verifies one bundle image against its staged file (original hash) and
    // materializes its payload. Used serially by RestoreFromBundle and in
    // parallel by the eager restore's prepare phase.
    bool VerifyAndMaterialize(winand::elf::FrameworkBundle& bundle,
                              winand::elf::BundleImage& entry_image,
                              const std::filesystem::path& path) {
        std::wstring bundle_error;
        if (!bundle.Materialize(entry_image, bundle_error)) {
            std::fprintf(stderr, "[WinAnd bundle] %s for %s; using pristine ELF loading\n",
                winand::encode_text(bundle_error, winand::Encoding::Utf8).c_str(),
                path.filename().string().c_str());
            std::fflush(stderr);
            return false;
        }
        winand::PackageFile original(path);
        const auto digest = winand::elf::BundleSha256(original.bytes());
        {
            // Seed the alias hash cache with the just-computed digest.
            std::error_code ec;
            const auto canonical = std::filesystem::weakly_canonical(path, ec);
            const auto size = std::filesystem::file_size(canonical, ec);
            const auto mtime = std::filesystem::last_write_time(canonical, ec)
                .time_since_epoch().count();
            if (!ec) {
                const std::lock_guard lock(file_hash_cache_mutex_);
                file_hash_cache_.insert_or_assign(
                    FileHashKey{canonical, size, static_cast<std::uint64_t>(mtime)}, digest);
            }
        }
        if (digest != entry_image.original_sha256) {
            RecordDiagnostic(L"bundle.original_hash.mismatch", L"elf.loading", L"warning",
                L"Staged ELF does not match bundle; using pristine ELF loading",
                path.filename().wstring());
            return false;
        }
        if (!entry_image.capture.admission.IsValid() ||
            !entry_image.capture.admission.MatchesSourceDigest(digest)) {
            RecordDiagnostic(L"bundle.admission.invalid", L"elf.loading", L"warning",
                L"Bundle execution admission does not match the staged source; using pristine ELF loading",
                path.filename().wstring());
            return false;
        }
        return true;
    }

    // Constructs one restored image from a prepared (verified+materialized)
    // bundle entry. Dependencies must already be constructed. Thread-safe
    // for concurrent calls with disjoint entries: shared state read here
    // (unwinder_, bionic_, graphics bridge) is immutable during a level.
    std::unique_ptr<winand::elf::Image> ConstructRestoredImage(
            const winand::elf::BundleData& data,
            const winand::elf::BundleImage& entry_image,
            const std::filesystem::path& path,
            const std::vector<const winand::elf::Image*>& dependencies,
            bool uses_bionic, std::int64_t& tls_delta,
            std::uint64_t preassigned_tls_module, bool flush_immediate = true) {
        const std::string filename = path.filename().string();
        if (!entry_image.capture.admission.IsValid() ||
            !entry_image.capture.admission.MatchesSourceDigest(entry_image.original_sha256))
            throw std::runtime_error("Cannot restore ELF snapshot without matching WUGE admission provenance");
        const std::uint64_t canonical = data.canonical_base +
            entry_image.canonical_offset;
        // Per-image resolution memo: bundle fixups repeat each imported
        // symbol many times (92k host fixups, ~36k distinct). Caching by
        // name within this image's construction is exact (same scope).
        struct TransparentHash {
            using is_transparent = void;
            std::size_t operator()(std::string_view value) const noexcept {
                return std::hash<std::string_view>{}(value);
            }
        };
        std::unordered_map<std::string, void*, TransparentHash,
                           std::equal_to<>> resolve_cache;
        resolve_cache.reserve(entry_image.capture.import_names.size());
        auto resolve = [&](std::string_view symbol) -> void* {
            const auto cached = resolve_cache.find(symbol);
            if (cached != resolve_cache.end()) return cached->second;
            void* target = ResolveGuestSymbol(symbol, dependencies, uses_bionic, filename);
            resolve_cache.emplace(symbol, target);
            return target;
        };
        auto resolve_tls = [&](std::string_view name)
            -> std::optional<winand::elf::Image::TlsSymbol> {
            for (const auto* dependency : dependencies) {
                if (auto symbol = dependency->FindTlsSymbol(name)) return symbol;
            }
            return std::nullopt;
        };
        std::unique_ptr<winand::elf::Image> image{new winand::elf::Image(
            entry_image.guest_path, entry_image.capture, entry_image.original_sha256, canonical, resolve, resolve_tls,
            winand::elf::Image::Initialization::deferred, true,
            entry_image.capture.tls_module_id, tls_delta, {},
            preassigned_tls_module, flush_immediate)};
        if (!missing_ && ::IsDebuggerPresent()) {
            try {
                const auto host = std::filesystem::absolute(path).u8string();
                image->PublishDebugMapping(std::string_view(
                    reinterpret_cast<const char*>(host.data()), host.size()));
            } catch (...) {}
        }
        return image;
    }

    // Restores one image from a bundle at its canonical offset. Returns
    // false so the caller falls back to pristine loading on any mismatch;
    // a partially restored image is never published.
    bool RestoreFromBundle(winand::elf::FrameworkBundle& bundle, bool& usable,
                           std::int64_t& tls_delta, const std::filesystem::path& path,
                           bool uses_bionic, bool already_verified = false) {
        if (!usable) return false;
        const auto& data = bundle.data();
        const std::string filename = path.filename().string();
        auto* entry_image = bundle.Find(filename);
        if (!entry_image) return false;
        try {
            if (!already_verified &&
                !VerifyAndMaterialize(bundle, *entry_image, path)) {
                usable = false;
                return false;
            }
            for (const auto& dep_name : entry_image->dependencies) {
                if (ProvidedByBionic(dep_name)) {
                    if (!bionic_) return false;
                    continue;
                }
                const auto dep_path = Find(dep_name);
                if (dep_path.empty()) return false;
                if (!images_.contains(dep_path)) {
                    const auto& dep = Load(dep_path, false);
                    static_cast<void>(dep);
                }
            }
            std::vector<const winand::elf::Image*> dependencies;
            dependencies.reserve(entry_image->dependencies.size());
            uses_bionic = uses_bionic || entry_image->uses_bionic;
            for (const auto& dep_name : entry_image->dependencies) {
                if (ProvidedByBionic(dep_name)) { uses_bionic = true; continue; }
                const auto dep_path = Find(dep_name);
                const auto loaded = images_.find(dep_path);
                if (loaded == images_.end() || !loaded->second) return false;
                dependencies.push_back(loaded->second.get());
            }
            auto image = ConstructRestoredImage(data, *entry_image, path,
                dependencies, uses_bionic, tls_delta, 0);
            if (!image) return false;
            const auto* raw_image = image.get();
            images_.emplace(path, std::move(image));
            RegisterBundleAliases(*entry_image, path);
            // The unwinder must be visible to import resolution as soon as it
            // is restored (it is first in manifest order); LoadGuestUnwinder
            // would otherwise set unwinder_ only after the eager loop.
            if (filename == "libwinand-unwind.so") unwinder_ = raw_image;
            return true;
        } catch (const std::exception& failure) {
            std::fprintf(stderr, "[WinAnd bundle] Restore of %s failed (%s); using pristine ELF loading\n",
                filename.c_str(), failure.what());
            std::fflush(stderr);
            return false;
        }
    }

    // Restores every not-yet-restored image of a bundle in manifest order.
    // Manifest order is capture construction order, so TLS module
    // registration order (and therefore frozen module IDs) matches capture
    // exactly instead of depending on lazy load order.
    bool RestoreBundleInOrder(winand::elf::FrameworkBundle& bundle, bool& usable,
                              std::int64_t& tls_delta, bool& in_progress) {
        if (!usable || in_progress) return true;
        const auto restore_started = std::chrono::steady_clock::now();
        in_progress = true;
        bundle_init_deferred_ = true;
        bool ok = true;
        // Phase 1 (parallel): resolve paths and verify/materialize every
        // image. Hashing dominates restore cost; TLS registration order is
        // unaffected because construction stays serial in manifest order.
        struct Prepared { std::filesystem::path path; bool ready = false; };
        std::vector<Prepared> prepared(bundle.data().images.size());
        size_t prepare_workers = 1;
        {
            const auto& entries = bundle.data().images;
            // Windows reports active logical processors across processor groups.
            // On SMT-enabled systems this exposes the second hardware thread
            // per physical core; use that capacity, bounded to avoid
            // unbounded thread creation on large multi-group workstations.
            prepare_workers = missing_ ? 1
                : (std::min)({entries.size(), kMaximumElfWorkers,
                    ActiveLogicalProcessorCount()});
            const auto prepare_one = [&](size_t index) {
                auto& slot = prepared[index];
                auto& entry = const_cast<winand::elf::BundleImage&>(entries[index]);
                slot.path = Find(entry.name);
                if (slot.path.empty() || images_.contains(slot.path)) return;
                try {
                    slot.ready = VerifyAndMaterialize(bundle, entry, slot.path);
                } catch (...) {
                    slot.ready = false;
                }
            };
            if (prepare_workers < 2) {
                for (size_t i = 0; i < entries.size(); ++i) prepare_one(i);
            } else {
                std::atomic_size_t next{};
                std::vector<std::jthread> workers;
                workers.reserve(prepare_workers);
                for (size_t worker = 0; worker < prepare_workers; ++worker) {
                    workers.emplace_back([&] {
                        for (size_t index = next.fetch_add(1, std::memory_order_relaxed);
                             index < entries.size();
                             index = next.fetch_add(1, std::memory_order_relaxed))
                            prepare_one(index);
                    });
                }
                workers.clear(); // join before phase 2 reads results
            }
        }
        const bool profile_phases = [] {
            wchar_t v[2]{};
            return ::GetEnvironmentVariableW(L"WINAND_PROFILE_ELF_PHASES", v, 2) == 1 && v[0] == L'1';
        }();
        auto segment_ms = [&](const char* label, std::chrono::steady_clock::time_point since) {
            if (!profile_phases) return since;
            const auto now = std::chrono::steady_clock::now();
            std::fprintf(stderr, "[WinAnd bundle segment] %s: %lld ms\n", label,
                static_cast<long long>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(now - since).count()));
            std::fflush(stderr);
            return now;
        };
        auto segment_start = std::chrono::steady_clock::now();
        RecordDiagnostic(L"bundle.prepare.completed", L"elf.loading", L"information",
            L"Prepared " + std::to_wstring(prepared.size()) + L" bundle images with " +
            std::to_wstring(prepare_workers) + L" workers in " +
            std::to_wstring(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - restore_started).count()) + L" ms");
        // Phase 2a (serial, manifest order): pre-register TLS modules so
        // their IDs match capture exactly. Templates come from the
        // materialized payloads, so no guest memory is needed yet.
        const auto& entries = bundle.data().images;
        std::vector<std::uint64_t> preassigned(entries.size(), 0);
        for (size_t index = 0; ok && index < entries.size(); ++index) {
            const auto& slot = prepared[index];
            if (slot.path.empty() || images_.contains(slot.path)) continue;
            if (!slot.ready) { usable = false; ok = false; break; }
            const auto& capture = entries[index].capture;
            if (!capture.tls_size) continue;
            const char* template_data = nullptr;
            if (capture.tls_initialized_size) {
                std::uint64_t cursor = 0;
                for (const auto& segment : capture.segments) {
                    if (capture.tls_segment_address >= segment.address &&
                        capture.tls_segment_address - segment.address <
                            segment.memory_size) {
                        template_data = capture.segment_bytes.data() + cursor +
                            (capture.tls_segment_address - segment.address);
                        break;
                    }
                    cursor += segment.memory_size;
                }
                if (!template_data) { usable = false; ok = false; break; }
            }
            const auto id = winand_tls_register(template_data,
                capture.tls_initialized_size, capture.tls_size,
                capture.tls_alignment);
            if (!id) { usable = false; ok = false; break; }
            preassigned[index] = id;
            const auto recorded = entries[index].capture.tls_module_id;
            if (!recorded) { usable = false; ok = false; break; }
            if (tls_delta == INT64_MIN)
                tls_delta = static_cast<std::int64_t>(id) -
                    static_cast<std::int64_t>(recorded);
            if (static_cast<std::int64_t>(id) !=
                static_cast<std::int64_t>(recorded) + tls_delta) {
                usable = false;
                ok = false;
                break;
            }
        }
        segment_start = segment_ms("tls-prep", segment_start);
        // Phase 2b: construct images using the pre-registered TLS IDs,
        // parallelized by dependency level (a level's dependencies are in
        // lower levels, hence already constructed). Initialization is
        // deferred until the whole bundle is mapped, mirroring pristine
        // graph loading.
        std::vector<std::filesystem::path> restored;
        std::uint64_t committed_end = 0;
        if (ok) {
            std::map<std::string, size_t> by_name;
            for (size_t i = 0; i < entries.size(); ++i) by_name[entries[i].name] = i;
            std::vector<std::unique_ptr<winand::elf::Image>> constructed(entries.size());
            std::vector<size_t> depths(entries.size(), 0);
            std::vector<char> depth_computed(entries.size(), 0);
            const std::function<size_t(size_t)> depth_of = [&](size_t index) -> size_t {
                if (depth_computed[index]) return depths[index];
                depth_computed[index] = 1; // DAG assumed (validated at capture)
                size_t depth = 0;
                for (const auto& dep_name : entries[index].dependencies) {
                    if (ProvidedByBionic(dep_name)) continue;
                    if (const auto it = by_name.find(dep_name); it != by_name.end())
                        depth = (std::max)(depth, depth_of(it->second) + 1);
                }
                return depths[index] = depth;
            };
            size_t max_depth = 0;
            for (size_t i = 0; i < entries.size(); ++i)
                max_depth = (std::max)(max_depth, depth_of(i));
            // Build dependency levels once. Re-scanning the entire image list
            // for every depth made a long dependency chain O(images * depth).
            std::vector<std::vector<size_t>> level_indices(max_depth + 1);
            for (size_t i = 0; i < entries.size(); ++i) {
                if (!prepared[i].path.empty() && !images_.contains(prepared[i].path))
                    level_indices[depths[i]].push_back(i);
            }
            // Serial levels: parallel construction measured SLOWER
            // (2680ms vs 1570ms) -- per-image VirtualAlloc/VirtualProtect
            // and registry locks serialize on kernel locks.
            const size_t worker_count = 1;
            const auto construct_one = [&](size_t index) {
                const auto& entry = entries[index];
                const auto image_started = std::chrono::steady_clock::now();
                std::vector<const winand::elf::Image*> dependencies;
                bool uses_bionic = entry.uses_bionic;
                for (const auto& dep_name : entry.dependencies) {
                    if (ProvidedByBionic(dep_name)) {
                        uses_bionic = true;
                        if (!bionic_) throw std::runtime_error("libbionic unavailable");
                        continue;
                    }
                    const winand::elf::Image* dependency = nullptr;
                    if (const auto it = by_name.find(dep_name); it != by_name.end())
                        dependency = constructed[it->second].get();
                    if (!dependency) {
                        const auto dep_path = Find(dep_name);
                        const auto loaded = dep_path.empty()
                            ? images_.end() : images_.find(dep_path);
                        if (loaded != images_.end()) dependency = loaded->second.get();
                    }
                    if (!dependency)
                        throw std::runtime_error("Bundle dependency missing: " + dep_name);
                    dependencies.push_back(dependency);
                }
                constructed[index] = ConstructRestoredImage(bundle.data(), entry,
                    prepared[index].path, dependencies, uses_bionic, tls_delta,
                    preassigned[index], false);
                if (!constructed[index])
                    throw std::runtime_error("Bundle image construction failed");
                if (profile_phases) {
                    const auto elapsed = std::chrono::duration_cast<
                        std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                            image_started).count();
                    if (elapsed >= 100) {
                        std::fprintf(stderr,
                            "[WinAnd bundle image] %s: construct=%lld ms, allocation=%llu, "
                            "segment_bytes=%zu, functions=%zu, static_ranges=%zu, "
                            "fixups=%zu, dependencies=%zu\n",
                            entry.name.c_str(), static_cast<long long>(elapsed),
                            static_cast<unsigned long long>(entry.capture.allocation_size),
                            entry.capture.segment_bytes.size(),
                            entry.capture.functions.size(),
                            entry.capture.guest_code_ranges.size(),
                            entry.capture.fixups.size(), entry.dependencies.size());
                        std::fflush(stderr);
                    }
                }
            };
            for (size_t level = 0; ok && level < level_indices.size(); ++level) {
                const auto& indices = level_indices[level];
                std::vector<std::exception_ptr> failures(indices.size());
                std::atomic_size_t next{};
                const auto run_one = [&](size_t slot_index) {
                    try {
                        construct_one(indices[slot_index]);
                    } catch (...) {
                        failures[slot_index] = std::current_exception();
                    }
                };
                if (worker_count < 2 || indices.size() < 2) {
                    for (size_t i = 0; i < indices.size(); ++i) run_one(i);
                } else {
                    std::vector<std::jthread> workers;
                    workers.reserve(worker_count);
                    for (size_t worker = 0; worker < worker_count; ++worker) {
                        workers.emplace_back([&] {
                            for (size_t s = next.fetch_add(1, std::memory_order_relaxed);
                                 s < indices.size();
                                 s = next.fetch_add(1, std::memory_order_relaxed))
                                run_one(s);
                        });
                    }
                    workers.clear(); // join before publishing this level
                }
                for (const auto& failure : failures) {
                    if (!failure) continue;
                    try {
                        std::rethrow_exception(failure);
                    } catch (const std::exception& e) {
                        std::fprintf(stderr, "[WinAnd bundle] Restore failed (%s); "
                            "using pristine ELF loading\n", e.what());
                    }
                    std::fflush(stderr);
                    usable = false;
                    ok = false;
                    break;
                }
                if (!ok) break;
                for (const size_t index : indices) {
                    const auto* raw = constructed[index].get();
                    images_.emplace(prepared[index].path, std::move(constructed[index]));
                    const auto alias_t0 = std::chrono::steady_clock::now();
                    RegisterBundleAliases(entries[index], prepared[index].path);
                    if (profile_phases)
                        alias_us_ += std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - alias_t0).count();
                    restored.push_back(prepared[index].path);
                    committed_end = (std::max)(committed_end,
                        entries[index].canonical_offset +
                            entries[index].capture.allocation_size);
                    if (entries[index].name == "libwinand-unwind.so") unwinder_ = raw;
                }
            }
        }
        segment_start = segment_ms("construct+aliases", segment_start);
        winand::elf::PrintPhaseTotalsIfRequested();
        if (profile_phases) {
            std::fprintf(stderr, "[WinAnd bundle segment] aliases: %llu ms\n",
                static_cast<unsigned long long>(alias_us_ / 1000));
            std::fflush(stderr);
        }
        bundle_init_deferred_ = false;
        // Flush only the committed extent, not the whole reservation:
        // the framework arena reserves ~20GB but images occupy the
        // first portion; flushing the full range costs ~1s of page walks.
        if (ok && committed_end &&
            !::FlushInstructionCache(GetCurrentProcess(),
                reinterpret_cast<void*>(static_cast<std::uintptr_t>(
                    bundle.data().canonical_base)),
                static_cast<size_t>(committed_end))) {
            std::fprintf(stderr, "[WinAnd bundle] Arena instruction cache flush failed; "
                "using pristine ELF loading\n");
            std::fflush(stderr);
            usable = false;
            ok = false;
        }
        segment_start = segment_ms("arena-flush", segment_start);
        RecordDiagnostic(L"bundle.construct.completed", L"elf.loading", L"information",
            L"Constructed bundle images; elapsed " +
            std::to_wstring(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - restore_started).count()) + L" ms");
        if (ok && !suppress_bundle_initializers_) {
            // Initialize in pristine DFS post-order over the bundle's
            // dependency graph (roots in manifest order), matching the
            // order pristine Load() would use.
            std::map<std::string, const winand::elf::BundleImage*> by_name;
            for (const auto& entry : bundle.data().images) by_name[entry.name] = &entry;
            std::set<std::string> visited;
            std::vector<std::filesystem::path> init_order;
            const std::function<void(const winand::elf::BundleImage*)> visit =
                [&](const winand::elf::BundleImage* entry) {
                    if (!visited.insert(entry->name).second) return;
                    for (const auto& dep_name : entry->dependencies) {
                        if (ProvidedByBionic(dep_name)) continue;
                        if (const auto it = by_name.find(dep_name); it != by_name.end())
                            visit(it->second);
                    }
                    if (const auto path = Find(entry->name); !path.empty() &&
                        images_.contains(path))
                        init_order.push_back(path);
                };
            for (const auto& entry : bundle.data().images) visit(&entry);
            for (const auto& dep_path : init_order) {
                try {
                    images_.at(dep_path)->Initialize();
                } catch (...) {
                    usable = false;
                    ok = false;
                    break;
                }
            }
        }
        RecordDiagnostic(L"bundle.restore.completed", L"elf.loading", L"information",
            L"Restored bundle in " +
            std::to_wstring(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - restore_started).count()) + L" ms");
        in_progress = false;
        return ok;
    }

    bool LoadFromBundle(const std::filesystem::path& path, bool uses_bionic) {
        if (bundle_usable_ && !bundle_restoring_) {
            if (!bundle_restored_) {
                if (!RestoreBundleInOrder(bundle_, bundle_usable_, bundle_tls_delta_,
                                          bundle_restoring_))
                    return false;
                bundle_restored_ = bundle_usable_;
            }
            if (images_.contains(path)) return true;
            // Not a framework image: fall through to the app bundle.
        } else if (RestoreFromBundle(bundle_, bundle_usable_, bundle_tls_delta_,
                                     path, uses_bionic)) {
            return true;
        }
        OpenAppBundleIfPresent();
        if (app_bundle_usable_ && !app_bundle_restoring_) {
            if (!app_bundle_restored_) {
                if (!RestoreBundleInOrder(app_bundle_, app_bundle_usable_,
                                          app_bundle_tls_delta_, app_bundle_restoring_))
                    return false;
                app_bundle_restored_ = app_bundle_usable_;
            }
            if (images_.contains(path)) return true;
        }
        return RestoreFromBundle(app_bundle_, app_bundle_usable_,
                                 app_bundle_tls_delta_, path, uses_bionic);
    }

    void RequireVerifiedAppOat() { restrict_unverified_data_oat_ = true; }

    void SetHostExe(const std::filesystem::path& host_exe) { host_exe_ = host_exe; }

    void AddAppRoot(const std::filesystem::path& path) {
        if (!path.empty()) app_roots_.push_back(path);
    }

    void AllowVerifiedAppOat(const std::filesystem::path& path) {
        std::error_code error;
        const auto canonical = std::filesystem::weakly_canonical(path, error);
        if (error || !std::filesystem::is_regular_file(canonical, error) || error)
            throw std::runtime_error("Validated app OAT is missing before ART startup");
        verified_app_oats_.insert(canonical);
    }

    bool RunGuestExecutable(const std::filesystem::path& path,
                            const std::vector<std::string>& arguments,
                            const std::vector<std::string>& environment,
                            std::wstring& error) {
        const auto& mapped = Load(path, true);
        return winand::runtime::RunGuestElfProcess(
            const_cast<winand::elf::Image&>(mapped), arguments, environment,
            path.generic_string(), error);
    }

    std::filesystem::path Find(std::string_view name) const {
        const auto filename = std::filesystem::path(winand::decode_text(name));
        if (filename != filename.filename() || filename.empty() ||
            filename == L"." || filename == L"..")
            throw std::runtime_error("Invalid ELF dependency name");
        // Dependencies repeatedly refer to the same installed libraries.
        // Cache successful lookups per loader; never cache a missing file.
        const std::lock_guard lock(paths_mutex_);
        if (const auto cached = paths_.find(filename); cached != paths_.end()) return cached->second;
        for (const auto& dir : dirs_) {
            const auto candidate = dir / filename;
            if (std::filesystem::is_regular_file(candidate)) {
                paths_.emplace(filename,candidate);
                return candidate;
            }
        }
        return {};
    }

    const winand::elf::Image& Load(const std::filesystem::path& path, bool uses_bionic = false) {
        const std::lock_guard loader_lock(load_mutex_);
        if (const auto loaded = images_.find(path); loaded != images_.end()) {
            if (!loaded->second)
                throw std::runtime_error("Circular ELF dependency: " + path.filename().string());
            return *loaded->second;
        }

        if (LoadFromBundle(path, uses_bionic)) {
            auto& restored = *images_.at(path);
            if (!bundle_init_deferred_) restored.Initialize();
            return restored;
        }

        std::map<std::filesystem::path, LoadNode> graph;
        std::map<std::filesystem::path, unsigned char> state;
        std::vector<std::filesystem::path> initialization_order;
        const bool profile = !missing_ && [] {
            wchar_t value[2]{};
            return ::GetEnvironmentVariableW(L"WINAND_PROFILE_ELF", value, 2) == 1 && value[0] == L'1';
        }();

        const auto discovery_started = profile ? std::chrono::steady_clock::now()
                                              : std::chrono::steady_clock::time_point{};
        std::function<size_t(const std::filesystem::path&, bool)> discover =
            [&](const std::filesystem::path& current, bool current_uses_bionic) -> size_t {
                if (const auto loaded = images_.find(current); loaded != images_.end()) {
                    if (!loaded->second)
                        throw std::runtime_error("Circular ELF dependency: " + current.filename().string());
                    return 0;
                }
                if (const auto seen = state.find(current); seen != state.end()) {
                    if (seen->second == 1)
                        throw std::runtime_error("Circular ELF dependency: " + current.filename().string());
                    return graph.at(current).depth;
                }

                state.emplace(current, 1);
                auto [entry, inserted] = graph.try_emplace(current);
                if (!inserted) throw std::runtime_error("Duplicate ELF dependency graph node");
                auto& node = entry->second;
                node.path = current;
                node.uses_bionic = current_uses_bionic;
                node.file_start = profile ? ::GetTickCount64() : 0;
                node.source = std::make_shared<winand::PackageFile>(current);
                node.file_done = profile ? ::GetTickCount64() : 0;
                if (snapshot_sink_) {
                    // Deterministic canonical slot: file size plus generous
                    // slack for BSS, thunks, and the syscall bridge. The
                    // arena is virtual-address space only; pages commit on
                    // use during loading.
                    constexpr std::uint64_t slot_align = 64 * 1024;
                    constexpr std::uint64_t slot_slack = 64ULL * 1024 * 1024;
                    const std::uint64_t estimate =
                        node.source->bytes().size() + slot_slack;
                    const std::uint64_t slot =
                        (estimate + slot_align - 1) / slot_align * slot_align;
                    snapshot_sink_->canonical_offsets[current] =
                        snapshot_sink_->cursor;
                    snapshot_sink_->cursor += slot;
                }

                for (auto& name : winand::elf::Image::NeededLibraries(node.source->bytes())) {
                    Dependency dependency;
                    dependency.name = std::move(name);
                    if (ProvidedByBionic(dependency.name)) {
                        if (!bionic_)
                            throw std::runtime_error("libbionic-win.dll is unavailable");
                        dependency.bionic = true;
                        node.uses_bionic = true;
                    } else {
                        dependency.path = Find(dependency.name);
                        if (dependency.path.empty())
                            throw std::runtime_error("Missing ELF dependency: " + dependency.name);
                        const auto dependency_depth = discover(dependency.path, false);
                        if (graph.contains(dependency.path))
                            node.depth = (std::max)(node.depth, dependency_depth + 1);
                    }
                    node.dependencies.push_back(std::move(dependency));
                }

                state[current] = 2;
                initialization_order.push_back(current);
                return node.depth;
            };

        discover(path, uses_bionic);

        if (profile) {
            const auto discovery_elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - discovery_started).count();
            std::uint64_t source_read_ms = 0;
            for (const auto& [image_path, node] : graph) {
                static_cast<void>(image_path);
                source_read_ms += node.file_done - node.file_start;
            }
            std::fprintf(stderr,
                "[WinAnd ELF] dependency discovery: images=%zu source_read_ms=%llu total_us=%lld\n",
                graph.size(), static_cast<unsigned long long>(source_read_ms),
                static_cast<long long>(discovery_elapsed));
            std::fflush(stderr);
        }

        std::map<size_t, std::vector<std::filesystem::path>> waves;
        for (const auto& image_path : initialization_order)
            waves[graph.at(image_path).depth].push_back(image_path);

        const auto mapping_started = std::chrono::steady_clock::now();
        size_t maximum_workers = 1;
        try {
            for (auto& [depth, paths] : waves) {
                const auto wave_started = profile ? std::chrono::steady_clock::now()
                                                   : std::chrono::steady_clock::time_point{};
                std::vector<std::unique_ptr<winand::elf::Image>> mapped(paths.size());
                std::vector<std::exception_ptr> failures(paths.size());
                const auto load_one = [&](size_t index) {
                    try {
                        const auto& node = std::as_const(graph).at(paths[index]);
                        mapped[index] = LoadOne(node);
                    } catch (...) {
                        failures[index] = std::current_exception();
                    }
                };

                const size_t hardware_threads = ActiveLogicalProcessorCount();
                const size_t worker_count = missing_ ? 1 : (std::min)({paths.size(),
                    elf_worker_limit_, hardware_threads, kMaximumElfWorkers});
                maximum_workers = (std::max)(maximum_workers, worker_count);
                if (worker_count < 2) {
                    for (size_t i = 0; i < paths.size(); ++i) load_one(i);
                } else {
                    std::atomic_size_t next{};
                    std::vector<std::jthread> workers;
                    workers.reserve(worker_count);
                    for (size_t worker = 0; worker < worker_count; ++worker) {
                        workers.emplace_back([&] {
                            for (size_t index = next.fetch_add(1, std::memory_order_relaxed);
                                 index < paths.size();
                                 index = next.fetch_add(1, std::memory_order_relaxed))
                                load_one(index);
                        });
                    }
                    workers.clear(); // jthread destructors join before the wave is inspected.
                }
                if (profile) {
                    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - wave_started).count();
                    std::fprintf(stderr,
                        "[WinAnd ELF] dependency wave: depth=%zu images=%zu workers=%zu map_us=%lld%s%s\n",
                        depth, paths.size(), worker_count, static_cast<long long>(elapsed),
                        paths.size() == 1 ? " image=" : "",
                        paths.size() == 1 ? paths.front().filename().string().c_str() : "");
                    std::fflush(stderr);
                }

                for (const auto& failure : failures)
                    if (failure) std::rethrow_exception(failure);

                std::vector<std::filesystem::path> published;
                try {
                    published.reserve(paths.size());
                    for (size_t i = 0; i < paths.size(); ++i) {
                        if (!mapped[i]) throw std::runtime_error("ELF mapping wave produced no image");
                        const auto [entry, inserted] = images_.emplace(paths[i], std::move(mapped[i]));
                        if (!inserted) throw std::runtime_error("ELF image was concurrently published");
                        published.push_back(entry->first);
                    }
                } catch (...) {
                    for (const auto& published_path : published) {
                        const auto entry = images_.find(published_path);
                        if (entry != images_.end()) {
                            handles_.erase(entry->second.get());
                            images_.erase(entry);
                        }
                    }
                    throw;
                }

                for (const auto& image_path : paths) graph.at(image_path).source.reset();
            }
        } catch (...) {
            // Initializers have not run yet. Do not leave a partially mapped
            // graph cached for a later retry.
            for (const auto& image_path : initialization_order) {
                const auto entry = images_.find(image_path);
                if (entry == images_.end()) continue;
                handles_.erase(entry->second.get());
                images_.erase(entry);
            }
            throw;
        }

        const auto mapping_elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - mapping_started).count();
        RecordDiagnostic(L"elf.dependency_graph.mapped", L"elf.loading", L"information",
            L"Mapped " + std::to_wstring(graph.size()) + L" ELF images in " +
            std::to_wstring(waves.size()) + L" dependency waves; worker limit " +
            std::to_wstring(maximum_workers) + L"; mapping took " +
            std::to_wstring(mapping_elapsed) + L" microseconds",
            path.filename().wstring());
        for (const auto& [image_path, node] : graph) {
            static_cast<void>(node);
            const auto image = images_.find(image_path);
            if (image == images_.end() || !image->second) continue;
            RecordDiagnostic(L"elf.image.mapping", L"elf.loading", L"information",
                L"base=" + std::to_wstring(reinterpret_cast<std::uintptr_t>(
                    image->second->MappingBase())) + L"; size=" +
                    std::to_wstring(image->second->MappingSize()),
                image_path.filename().wstring());
        }

        const auto initialization_started = std::chrono::steady_clock::now();
        // Capture mode snapshots pre-initializer state by design; running
        // guest ctors is unnecessary and can abort (e.g. FIPS self-tests
        // outside their normal init order).
        for (size_t index = 0; !snapshot_sink_ && index < initialization_order.size(); ++index) {
            const auto entry = images_.find(initialization_order[index]);
            if (entry == images_.end() || !entry->second)
                throw std::runtime_error("ELF image disappeared before initialization");
            try {
                entry->second->Initialize();
            } catch (...) {
                for (size_t pending = index; pending < initialization_order.size(); ++pending) {
                    const auto uninitialized = images_.find(initialization_order[pending]);
                    if (uninitialized == images_.end()) continue;
                    handles_.erase(uninitialized->second.get());
                    images_.erase(uninitialized);
                }
                throw;
            }
        }
        if (profile) {
            const auto initialization_elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - initialization_started).count();
            std::fprintf(stderr, "[WinAnd ELF] dependency graph: images=%zu waves=%zu max_workers=%zu map_us=%lld init_us=%lld\n",
                graph.size(), waves.size(), maximum_workers,
                static_cast<long long>(mapping_elapsed), static_cast<long long>(initialization_elapsed));
            std::fflush(stderr);
        }

        return *images_.at(path);
    }

private:
    std::unique_ptr<winand::elf::Image> LoadOne(const LoadNode& node) {
            const auto& path = node.path;
            bool uses_bionic = node.uses_bionic;
            // Snapshots must be portable to hosts without FS hardware.
            wchar_t profile_value[2]{};
            const bool profile = !missing_ && ::GetEnvironmentVariableW(L"WINAND_PROFILE_ELF", profile_value, 2) == 1 && profile_value[0] == L'1';
            const auto file_start = node.file_start;
            const auto file_done = node.file_done;
            const auto plan_start = profile ? ::GetTickCount64() : 0;
            if (!node.source) throw std::runtime_error("ELF source mapping was released before load");
            const auto& file = *node.source;
            PlanTimingScope plan_profile(profile);
            auto fips_plan = path;
            fips_plan += L".winand-fips.bin";
            if (std::filesystem::exists(fips_plan) && missing_)
                throw std::runtime_error("BoringCrypto preparation requires normal ELF loading");
            const OriginalElf original{file.bytes(), {}};
            TranslationSites sites;
            std::vector<winand::elf::Image::PreparedTlsPatch> tls;
            std::vector<char> packed_tls_plan;
            if (auto packed = ReadPackedTls(path, original, packed_tls_plan)) {
                sites.gs = std::move(packed->gs_sites);
                sites.fs = std::move(packed->fs_sites);
                sites.syscalls = std::move(packed->syscall_sites);
                tls = std::move(packed->patches);
            } else {
                auto binary_plan = path;
                binary_plan += L".winand-tls.bin";
                throw std::runtime_error("Missing packed guest TLS admission plan: " + binary_plan.string());
            }
            std::optional<winand::PackageFile> prepared;
            auto executable = file.bytes();
            std::vector<winand::elf::Image::FusedSyscallSite> fused_syscalls;
            std::vector<char> syscall_plan_bytes;
            std::optional<std::span<const char>> translated_syscall_image;
            const auto syscall_encoding = ReadPreparedSyscalls(path, original, prepared,
                executable, sites.syscalls, fused_syscalls, syscall_plan_bytes,
                translated_syscall_image);
            bool syscall_direct = true;
            const auto fips_image = ReadPreparedFips(path, original, executable, sites, tls,
                fused_syscalls, syscall_encoding, syscall_direct);
            if (!fips_image.empty()) {
                executable = fips_image;
                RecordDiagnostic(L"guest.fips.expected.prepared", L"elf.loading", L"information",
                    L"Verified translated BoringCrypto integrity reference (not FIPS validated)", path.filename().wstring());
            }
            auto admission = winand::runtime::GuestExecutionAdmissionFactory::Create(
                packed_tls_plan, syscall_plan_bytes, original.bytes,
                translated_syscall_image, executable, !fips_image.empty());
            if (profile) {
                const auto plan_done = ::GetTickCount64();
                const auto name = winand::encode_text(path.filename().wstring(), winand::Encoding::Utf8);
                std::fprintf(stderr, "[WinAnd ELF] %s: open=%llu ms, read+verify translation plan=%llu ms\n",
                    name.c_str(), static_cast<unsigned long long>(file_done - file_start),
                    static_cast<unsigned long long>(plan_done - plan_start));
                const auto micros = [](PlanClock::duration duration) {
                    return static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(duration).count());
                };
                const auto& timing = plan_profile.timings;
                const auto other = PlanClock::now() - plan_profile.started - timing.open - timing.parse - timing.hash;
                std::fprintf(stderr, "[WinAnd ELF] %s: file_io_us=%lld, parse_alloc_us=%lld, cng_hash_us=%lld, validation_other_us=%lld\n",
                    name.c_str(), micros(timing.open), micros(timing.parse), micros(timing.hash), micros(other));
                std::fflush(stderr);
            }
            const auto relative = path.lexically_relative(system_).generic_u8string();
            std::string guest_path;
            if (!relative.empty() && !relative.starts_with(u8"../")) {
                guest_path = (relative.starts_with(u8"apex/") ? "/" : "/system/") +
                    std::string(relative.begin(), relative.end());
            } else {
                const auto host = path.generic_u8string();
                if (host.size() >= 3 && host[1] == u8':' && host[2] == u8'/')
                    guest_path = "/mnt/" + std::string(1, static_cast<char>(host[0])) +
                        std::string(host.begin() + 2, host.end());
            }
            std::vector<const winand::elf::Image*> dependencies;
            dependencies.reserve(node.dependencies.size());
            size_t dependency_index = 0;
            winand::elf::Image::ReportMissingImport report;
            if (missing_) {
                report = [&](std::string_view symbol) {
                    (*missing_)[std::string(symbol)].insert(winand::encode_text(
                        path.filename().wstring(), winand::Encoding::Utf8));
                };
            }
            const auto image_map_started = profile ? std::chrono::steady_clock::now()
                                                   : std::chrono::steady_clock::time_point{};
            winand::elf::Image::SnapshotCapture* capture_ptr = nullptr;
            std::optional<std::uint64_t> preferred_base;
            if (snapshot_sink_) {
                snapshot_sink_->construction_order.push_back(path);
                snapshot_sink_->guest_paths[path] = guest_path;
                snapshot_sink_->original_hashes[path] =
                    winand::elf::BundleSha256(file.bytes());
                auto& deps = snapshot_sink_->dependencies[path];
                for (const auto& dependency : node.dependencies)
                    deps.push_back(dependency.name);
                snapshot_sink_->uses_bionic[path] = uses_bionic || node.uses_bionic;
                capture_ptr = &snapshot_sink_->captures[path];
                preferred_base = snapshot_sink_->canonical_base +
                    snapshot_sink_->canonical_offsets.at(path);
            }
            auto image = std::make_unique<winand::elf::Image>(executable,
                std::move(admission),
                [&](std::string_view symbol) -> void* {
                    return ResolveGuestSymbol(symbol, dependencies, uses_bionic,
                        path.filename().string());
                },
                [&](std::string_view name) {
                    if (dependency_index >= node.dependencies.size() ||
                        node.dependencies[dependency_index].name != name)
                        throw std::runtime_error("ELF dependency order changed during graph loading");
                    const auto& dependency = node.dependencies[dependency_index++];
                    if (dependency.bionic) {
                        if (!bionic_)
                            throw std::runtime_error("libbionic-win.dll is unavailable");
                        uses_bionic = true;
                        return;
                    }
                    const auto& loaded_images = std::as_const(images_);
                    const auto loaded = loaded_images.find(dependency.path);
                    if (loaded == loaded_images.end() || !loaded->second)
                        throw std::runtime_error("ELF dependency was not mapped before its user: " + dependency.name);
                    dependencies.push_back(loaded->second.get());
                }, guest_path, std::move(report), winand::elf::Image::Initialization::deferred,
                [&](std::string_view name) -> std::optional<winand::elf::Image::TlsSymbol> {
                    for (const auto* dependency : dependencies) {
                        if (auto symbol = dependency->FindTlsSymbol(name)) return symbol;
                    }
                    return std::nullopt;
                }, std::span<const winand::elf::Image::CodePatch>{}, sites.gs, sites.syscalls, sites.fs,
                syscall_encoding, tls, fused_syscalls, syscall_direct,
                preferred_base, capture_ptr);
            if (dependency_index != node.dependencies.size())
                throw std::runtime_error("ELF dependency graph did not cover every DT_NEEDED entry");
            if (profile) {
                const auto image_map_us = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - image_map_started).count();
                const auto name = winand::encode_text(path.filename().wstring(), winand::Encoding::Utf8);
                std::fprintf(stderr, "[WinAnd ELF] %s: image_map_us=%lld\n", name.c_str(),
                    static_cast<long long>(image_map_us));
                std::fflush(stderr);
            }
            if (!missing_ && ::IsDebuggerPresent()) {
                try {
                    const auto host = std::filesystem::absolute(path).u8string();
                    image->PublishDebugMapping(std::string_view(reinterpret_cast<const char*>(host.data()), host.size()));
                } catch (...) {} // Debug announcements are optional.
            }
            return image;
    }

    const winand::elf::Image* unwinder_ = nullptr;
    enum class Namespace { Default, System, Art, Conscrypt, Statsd };
    static void* OpenLibrary(void* context, const char* name, int flags) noexcept {
        return Open(context, name, flags, Namespace::Default);
    }

    static void* OpenSystemLibrary(void* context, const char* name, int flags) noexcept {
        return Open(context, name, flags, Namespace::System);
    }

    static void* OpenArtLibrary(void* context, const char* name, int flags) noexcept {
        return Open(context, name, flags, Namespace::Art);
    }

    static void* OpenConscryptLibrary(void* context, const char* name, int flags) noexcept {
        return Open(context, name, flags, Namespace::Conscrypt);
    }

    static void* OpenStatsdLibrary(void* context, const char* name, int flags) noexcept {
        return Open(context, name, flags, Namespace::Statsd);
    }

    static android_namespace_t* CreateNamespace(void* context, const char* name,
        const char* library_path, const char* default_path, std::uint64_t type,
        const char* permitted_path, android_namespace_t* parent) noexcept {
        return static_cast<ArtLibraries*>(context)->CreateNamespace(
            name, library_path, default_path, type, permitted_path, parent);
    }

    static bool LinkNamespaces(void* context, android_namespace_t* from,
        android_namespace_t* to, const char* sonames) noexcept {
        return static_cast<ArtLibraries*>(context)->LinkNamespaces(from, to, sonames);
    }

    static void* OpenNamespace(void* context, android_namespace_t* library_namespace,
        const char* name, int flags, uint64_t extension_flags) noexcept {
        return static_cast<ArtLibraries*>(context)->OpenNamespace(
            library_namespace, name, flags, extension_flags);
    }

    static void* Open(void* context, const char* name, int flags, Namespace library_namespace) noexcept {
        auto& libraries = *static_cast<ArtLibraries*>(context);
        const std::lock_guard loader_lock(libraries.load_mutex_);
        try {
            void* handle = &libraries;
            if (name && !ProvidedByBionic(name)) {
                std::filesystem::path path;
                if (library_namespace != Namespace::Default) {
                    const std::filesystem::path filename(winand::decode_text(name));
                    if (filename.empty() || filename != filename.filename() ||
                        filename == L"." || filename == L"..") return nullptr;
                    if (library_namespace == Namespace::Conscrypt) {
                        path = libraries.system_ / L"apex/com.android.conscrypt/lib64" / filename;
                    } else if (library_namespace == Namespace::Statsd) {
                        path = libraries.system_ / L"apex/com.android.os.statsd/lib64" / filename;
                    } else if (library_namespace == Namespace::Art) {
                        path = libraries.system_ / L"apex/com.android.art/lib64" / filename;
                        if (filename == L"libicu_jni.so" && !std::filesystem::is_regular_file(path))
                            path = libraries.system_ / L"apex/com.android.i18n/lib64" / filename;
                    } else {
                        path = libraries.system_ / L"lib64" / filename;
                        // The staged system public library list exports these i18n APEX libraries.
                        const bool public_icu = filename == L"libicu.so" || filename == L"libicui18n.so" ||
                            filename == L"libicuuc.so";
                        if (public_icu && !std::filesystem::is_regular_file(path))
                            path = libraries.system_ / L"apex/com.android.i18n/lib64" / filename;
                        const bool art_system_library = filename == L"libnativehelper.so" ||
                            filename == L"libjdwp.so" || filename == L"libdt_socket.so";
                        if (art_system_library && !std::filesystem::is_regular_file(path))
                            path = libraries.system_ / L"apex/com.android.art/lib64" / filename;
                    }
                    if (!std::filesystem::is_regular_file(path)) return nullptr;
                } else {
                    path = libraries.Find(name);
                }
                if (path.empty() || ((flags & RTLD_NOLOAD) && !libraries.images_.contains(path)))
                    return nullptr;
                handle = const_cast<winand::elf::Image*>(&libraries.Load(path));
            } else if (name) {
                handle = libraries.bionic_;
                if (!handle) return nullptr;
            }
            ++libraries.handles_[handle];
            return handle;
        } catch (const std::exception& failure) {
            std::fprintf(stderr, "ART dlopen(%s): %s\n", name ? name : "(null)", failure.what());
            return nullptr;
        } catch (...) {
            return nullptr;
        }
    }

    static bool AppendPathList(const char* guest_paths,
                               std::vector<std::filesystem::path>& result) {
        if (!guest_paths || !*guest_paths) return true;
        std::string_view remaining(guest_paths);
        while (!remaining.empty()) {
            const size_t separator = remaining.find(':');
            const auto entry = remaining.substr(0, separator);
            if (entry.empty()) return false;
            const auto host = GuestPathToHost(entry);
            if (!host) return false;
            if (std::ranges::find(result, *host) == result.end()) result.push_back(*host);
            if (separator == remaining.npos) break;
            remaining.remove_prefix(separator + 1);
        }
        return true;
    }

    static std::optional<std::filesystem::path> GuestPathToHost(std::string_view guest_path) {
        if (!guest_path.starts_with("/mnt/") || guest_path.size() < 8 ||
            !((guest_path[5] >= 'A' && guest_path[5] <= 'Z') ||
              (guest_path[5] >= 'a' && guest_path[5] <= 'z')) || guest_path[6] != '/')
            return std::nullopt;
        const auto wide_guest = winand::decode_text(guest_path);
        std::wstring host;
        host.reserve(wide_guest.size());
        host.push_back(wide_guest[5]);
        host += L":\\";
        host.append(wide_guest.begin() + 7, wide_guest.end());
        std::replace(host.begin() + 2, host.end(), L'/', L'\\');
        const std::filesystem::path result(host);
        for (const auto& component : result) {
            if (component == L"..") return std::nullopt;
        }
        return result.lexically_normal();
    }

    static bool IsWithin(const std::filesystem::path& candidate,
                         const std::filesystem::path& root) {
        const auto relative = candidate.lexically_normal().lexically_relative(root.lexically_normal());
        if (relative.empty()) return candidate.lexically_normal() == root.lexically_normal();
        if (relative.is_absolute()) return false;
        const auto first = *relative.begin();
        return first != L"..";
    }

    static bool ValidSoname(std::string_view soname) noexcept {
        return !soname.empty() && soname != "." && soname != ".." &&
            soname.find_first_of("/\\") == soname.npos && soname.ends_with(".so") &&
            soname.find_first_not_of(
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_+.-") == soname.npos;
    }

    android_namespace_t* ExportedNamespace(std::string_view name) noexcept {
        if (name == "system" && backend_.open_system)
            return reinterpret_cast<android_namespace_t*>(&backend_.open_system);
        if (name == "com_android_art" && backend_.open_art)
            return reinterpret_cast<android_namespace_t*>(&backend_.open_art);
        if (name == "com_android_conscrypt" && backend_.open_conscrypt)
            return reinterpret_cast<android_namespace_t*>(&backend_.open_conscrypt);
        if (name == "com_android_os_statsd" && backend_.open_statsd)
            return reinterpret_cast<android_namespace_t*>(&backend_.open_statsd);
        return nullptr;
    }

    NamespaceRecord* FindNamespace(android_namespace_t* raw) noexcept {
        if (!raw) return nullptr;
        for (const auto& entry : namespaces_) {
            if (reinterpret_cast<android_namespace_t*>(entry.get()) == raw) return entry.get();
        }
        return nullptr;
    }

    android_namespace_t* CreateNamespace(const char* name, const char* library_path,
        const char* default_path, std::uint64_t type, const char* permitted_path,
        android_namespace_t* parent) noexcept {
        try {
            constexpr std::uint64_t supported_type = 1u | 2u | UINT64_C(0x08000000) |
                UINT64_C(0x10000000);
            if (!name || !*name || std::strlen(name) > 255 || (type & ~supported_type) ||
                !(type & 1u) || (library_path && std::strlen(library_path) > 32768) ||
                (default_path && std::strlen(default_path) > 32768) ||
                (permitted_path && std::strlen(permitted_path) > 32768)) return nullptr;

            std::lock_guard lock(load_mutex_);
            if (!parent) parent = ExportedNamespace("system");
            if (!parent || (!FindNamespace(parent) &&
                parent != ExportedNamespace("system") && parent != ExportedNamespace("com_android_art") &&
                parent != ExportedNamespace("com_android_conscrypt") &&
                parent != ExportedNamespace("com_android_os_statsd"))) return nullptr;

            auto record = std::make_unique<NamespaceRecord>();
            record->name = name;
            record->type = type;
            record->parent = parent;
            if (permitted_path) record->permitted_paths = permitted_path;
            if (!AppendPathList(library_path, record->search_paths) ||
                !AppendPathList(default_path, record->search_paths) ||
                record->search_paths.empty()) return nullptr;
            const auto* raw = reinterpret_cast<android_namespace_t*>(record.get());
            namespaces_.push_back(std::move(record));
            std::fprintf(stderr, "[WinAnd ELF] linker namespace created: %s paths=%zu isolated=%u\n",
                name, namespaces_.back()->search_paths.size(), static_cast<unsigned>(type & 1u));
            return const_cast<android_namespace_t*>(raw);
        } catch (...) {
            return nullptr;
        }
    }

    bool LinkNamespaces(android_namespace_t* from, android_namespace_t* to,
                        const char* sonames) noexcept {
        try {
            if (!sonames || !*sonames) return false;
            std::lock_guard lock(load_mutex_);
            auto* source = FindNamespace(from);
            if (!source || (!FindNamespace(to) &&
                to != ExportedNamespace("system") && to != ExportedNamespace("com_android_art") &&
                to != ExportedNamespace("com_android_conscrypt") &&
                to != ExportedNamespace("com_android_os_statsd"))) return false;

            std::string_view remaining(sonames);
            std::vector<std::string_view> names;
            while (!remaining.empty()) {
                const size_t separator = remaining.find(':');
                const auto soname = remaining.substr(0, separator);
                if (!ValidSoname(soname)) return false;
                names.push_back(soname);
                if (separator == remaining.npos) break;
                remaining.remove_prefix(separator + 1);
            }
            for (const auto soname : names) {
                const auto [entry, inserted] = source->links.emplace(std::string(soname), to);
                if (!inserted && entry->second != to) return false;
            }
            return true;
        } catch (...) {
            return false;
        }
    }

    void* OpenNamespace(android_namespace_t* raw, const char* name, int flags,
                        uint64_t extension_flags) noexcept {
        try {
            constexpr int supported_flags = RTLD_LAZY | RTLD_NOW | RTLD_NOLOAD |
                RTLD_GLOBAL | RTLD_NODELETE;
            constexpr uint64_t force_load_only = ANDROID_DLEXT_FORCE_LOAD;
            if (!name || !*name || (flags & ~supported_flags) ||
                (extension_flags & ~static_cast<uint64_t>(ANDROID_DLEXT_USE_NAMESPACE |
                    force_load_only)) ||
                (!raw && extension_flags != force_load_only))
                return nullptr;
            if (extension_flags & ANDROID_DLEXT_FORCE_LOAD) {
                if (const auto oat_path = winand::runtime::ResolveGuestOatPath(
                        name, data_root_, system_, app_roots_)) {
                    if (restrict_unverified_data_oat_ && IsWithin(*oat_path, data_root_) &&
                        !verified_app_oats_.contains(*oat_path))
                        return nullptr;
                    const std::lock_guard loader_lock(load_mutex_);
                    if ((flags & RTLD_NOLOAD) && !images_.contains(*oat_path)) return nullptr;
                    auto* handle = const_cast<winand::elf::Image*>(&Load(*oat_path));
                    ++handles_[handle];
                    RecordDiagnostic(L"art.oat.loaded", L"oat.loading", L"information",
                        L"Loaded verified, translated OAT ELF through the guest linker",
                        winand::decode_text(name));
                    return handle;
                }
                if (!raw) return nullptr;
            }
            if (!raw) return nullptr;
            if (raw == ExportedNamespace("system")) {
                return OpenSystemLibrary(this, name, flags);
            }
            if (raw == ExportedNamespace("com_android_art")) return OpenArtLibrary(this, name, flags);
            if (raw == ExportedNamespace("com_android_conscrypt")) return OpenConscryptLibrary(this, name, flags);
            if (raw == ExportedNamespace("com_android_os_statsd")) return OpenStatsdLibrary(this, name, flags);

            const std::string requested_name(name);
            const std::filesystem::path requested(winand::decode_text(requested_name));
            std::filesystem::path path;
            android_namespace_t* linked_namespace = nullptr;
            {
                std::lock_guard lock(load_mutex_);
                auto* record = FindNamespace(raw);
                if (!record) return nullptr;
                const auto guest_absolute = GuestPathToHost(requested_name);
                if (guest_absolute) {
                    for (const auto& root : record->search_paths) {
                        if (IsWithin(*guest_absolute, root) &&
                            std::filesystem::is_regular_file(*guest_absolute)) {
                            path = *guest_absolute;
                            break;
                        }
                    }
                } else if (requested.is_absolute()) {
                    const auto normalized = requested.lexically_normal();
                    for (const auto& root : record->search_paths) {
                        if (IsWithin(normalized, root) && std::filesystem::is_regular_file(normalized)) {
                            path = normalized;
                            break;
                        }
                    }
                } else {
                    if (requested.empty() || requested != requested.filename() ||
                        requested == L"." || requested == L"..") return nullptr;
                    for (const auto& root : record->search_paths) {
                        const auto candidate = (root / requested).lexically_normal();
                        if (IsWithin(candidate, root) && std::filesystem::is_regular_file(candidate)) {
                            path = candidate;
                            break;
                        }
                    }
                }

                if (path.empty()) {
                    const auto soname = std::filesystem::path(requested_name).filename().string();
                    const auto link = record->links.find(soname);
                    if (link != record->links.end() && !requested.has_parent_path())
                        linked_namespace = link->second;
                    else return nullptr;
                } else {
                    if ((flags & RTLD_NOLOAD) && !images_.contains(path)) return nullptr;
                    auto* handle = const_cast<winand::elf::Image*>(&Load(path));
                    ++handles_[handle];
                    return handle;
                }
            }
            return linked_namespace
                ? OpenNamespace(linked_namespace,
                    std::filesystem::path(requested_name).filename().string().c_str(), flags,
                    extension_flags)
                : nullptr;
        } catch (const std::exception& failure) {
            std::fprintf(stderr, "[WinAnd ELF] namespace dlopen(%s): %s\n", name, failure.what());
            return nullptr;
        } catch (...) {
            return nullptr;
        }
    }

    static void* FindSymbol(void* context, void* handle, const char* name) noexcept {
        auto& libraries = *static_cast<ArtLibraries*>(context);
        const std::lock_guard loader_lock(libraries.load_mutex_);
        if (handle && !libraries.handles_.contains(handle)) return nullptr;
        if (!handle || handle == &libraries) {
            for (const auto& [path, image] : libraries.images_) {
                if (image) {
                    if (auto* address = image->FindSymbol(name)) return address;
                }
            }
        } else if (handle != libraries.bionic_) {
            return static_cast<winand::elf::Image*>(handle)->FindSymbol(name);
        }
        return libraries.bionic_
            ? reinterpret_cast<void*>(GetProcAddress(libraries.bionic_, name)) : nullptr;
    }

    static int CloseLibrary(void* context, void* handle) noexcept {
        auto& libraries = *static_cast<ArtLibraries*>(context);
        const std::lock_guard loader_lock(libraries.load_mutex_);
        auto& handles = libraries.handles_;
        const auto entry = handles.find(handle);
        if (entry == handles.end()) return -1;
        if (--entry->second == 0) handles.erase(entry);
        return 0;
    }

    static int FindAddress(void* context, const void* address, Dl_info* info) noexcept {
        auto& libraries = *static_cast<ArtLibraries*>(context);
        const std::lock_guard loader_lock(libraries.load_mutex_);
        for (const auto& [path, image] : libraries.images_) {
            winand::elf::Image::AddressInfo entry{};
            if (image && image->DescribeAddress(address, entry)) {
                *info = {entry.path, entry.base, entry.symbol_name, entry.symbol_address};
                return 1;
            }
        }
        return 0;
    }

    const std::filesystem::path& system_;
    const std::vector<std::filesystem::path>& dirs_;
    std::vector<std::filesystem::path> app_roots_;
    const std::filesystem::path data_root_;
    std::set<std::filesystem::path> verified_app_oats_;
    bool restrict_unverified_data_oat_ = false;
    MissingImports* missing_;
    winand::runtime::AngleEglBridge* graphics_bridge_;
    bool angle_gpu_provider_;
    bool capture_android_logs_;
    size_t elf_worker_limit_ = 16;
    SnapshotSink* snapshot_sink_ = nullptr;
    winand::elf::FrameworkBundle bundle_;
    void* bundle_arena_ = nullptr;
    bool bundle_usable_ = false;
    std::int64_t bundle_tls_delta_ = INT64_MIN;
    winand::elf::FrameworkBundle app_bundle_;
    void* app_bundle_arena_ = nullptr;
    bool app_bundle_usable_ = false;
    bool app_bundle_tried_ = false;
    bool bundle_restored_ = false;
    bool app_bundle_restored_ = false;
    bool bundle_restoring_ = false;
    bool app_bundle_restoring_ = false;
    bool bundle_init_deferred_ = false;
    std::uint64_t alias_us_ = 0;
    bool suppress_bundle_initializers_ = false;
    std::int64_t app_bundle_tls_delta_ = INT64_MIN;
    std::filesystem::path host_exe_;
    mutable std::recursive_mutex load_mutex_;
    mutable std::mutex paths_mutex_;
    mutable std::map<std::filesystem::path,std::filesystem::path> paths_;
    HMODULE bionic_ = GetModuleHandleW(L"libbionic-win.dll");
    // Shared ownership: the same staged file reachable under several host
    // paths (bridge copies vs staged system copies) aliases one Image.
    std::map<std::filesystem::path, std::shared_ptr<winand::elf::Image>> images_;
    std::map<void*, size_t> handles_;
    std::vector<std::unique_ptr<NamespaceRecord>> namespaces_;
    WinAndDlBackend backend_{this, OpenLibrary, FindSymbol, CloseLibrary, FindAddress,
        OpenSystemLibrary, OpenArtLibrary, OpenConscryptLibrary, OpenStatsdLibrary,
        CreateNamespace, LinkNamespaces, OpenNamespace};
    const WinAndDlBackend* previous_backend_;
};

std::wstring QuoteWindowsArgument(std::wstring_view argument) {
    std::wstring result = L"\"";
    std::size_t slashes = 0;
    for (const wchar_t character : argument) {
        if (character == L'\\') {
            ++slashes;
            continue;
        }
        if (character == L'\"') {
            result.append(slashes * 2 + 1, L'\\');
            result.push_back(L'\"');
            slashes = 0;
            continue;
        }
        result.append(slashes, L'\\');
        slashes = 0;
        result.push_back(character);
    }
    result.append(slashes * 2, L'\\');
    result.push_back(L'\"');
    return result;
}

DWORD RunWindowsTool(const std::filesystem::path& executable,
                     const std::vector<std::wstring>& arguments,
                     DWORD timeout_ms,
                     const std::filesystem::path& output_log = {},
                     const std::atomic_bool* cancelled = nullptr) {
    std::wstring command = QuoteWindowsArgument(executable.wstring());
    for (const auto& argument : arguments) {
        command.push_back(L' ');
        command += QuoteWindowsArgument(argument);
    }
    if (command.size() >= 32767)
        throw std::runtime_error("WinAnd guest tool command line exceeds the Windows limit");
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    HANDLE log_handle = INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    if (!output_log.empty()) {
        log_handle = ::CreateFileW(output_log.c_str(), GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, &security, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (log_handle == INVALID_HANDLE_VALUE)
            throw std::system_error(static_cast<int>(::GetLastError()), std::system_category(),
                                    "Cannot create WinAnd guest tool log");
        startup.dwFlags |= STARTF_USESTDHANDLES;
        startup.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
        startup.hStdOutput = log_handle;
        startup.hStdError = log_handle;
    }
    PROCESS_INFORMATION process{};
    if (!::CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr,
            log_handle != INVALID_HANDLE_VALUE,
            CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
        const auto error = ::GetLastError();
        if (log_handle != INVALID_HANDLE_VALUE) ::CloseHandle(log_handle);
        throw std::system_error(static_cast<int>(error), std::system_category(),
                                "Cannot start WinAnd guest tool");
    }
    if (log_handle != INVALID_HANDLE_VALUE) ::CloseHandle(log_handle);
    ::CloseHandle(process.hThread);
    const auto started = std::chrono::steady_clock::now();
    for (;;) {
        const DWORD wait = ::WaitForSingleObject(process.hProcess, cancelled ? 100 : timeout_ms);
        if (wait == WAIT_OBJECT_0) break;
        if (wait == WAIT_FAILED) {
            const DWORD error = ::GetLastError();
            ::TerminateProcess(process.hProcess, ERROR_PROCESS_ABORTED);
            ::WaitForSingleObject(process.hProcess, INFINITE);
            ::CloseHandle(process.hProcess);
            throw std::system_error(static_cast<int>(error), std::system_category(),
                                    "Waiting for WinAnd guest tool failed");
        }
        if (cancelled && cancelled->load(std::memory_order_acquire)) {
            ::TerminateProcess(process.hProcess, ERROR_CANCELLED);
            ::WaitForSingleObject(process.hProcess, INFINITE);
            ::CloseHandle(process.hProcess);
            throw std::runtime_error("WinAnd guest tool was cancelled during app shutdown");
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
        if (elapsed >= timeout_ms) {
            ::TerminateProcess(process.hProcess, ERROR_TIMEOUT);
            ::WaitForSingleObject(process.hProcess, INFINITE);
            ::CloseHandle(process.hProcess);
            throw std::runtime_error("WinAnd guest tool exceeded its execution timeout");
        }
    }
    DWORD exit_code = ERROR_PROCESS_ABORTED;
    const bool have_exit_code = ::GetExitCodeProcess(process.hProcess, &exit_code) != FALSE;
    const DWORD error = have_exit_code ? ERROR_SUCCESS : ::GetLastError();
    ::CloseHandle(process.hProcess);
    if (!have_exit_code)
        throw std::system_error(static_cast<int>(error), std::system_category(),
                                "Cannot query WinAnd guest tool status");
    return exit_code;
}

std::filesystem::path PublishAppOatForApk(
    const winand::runtime::AppOatCacheFiles& cache,
    const std::filesystem::path& apk) {
    const auto oat_directory = apk.parent_path() / L"oat" / L"x86_64";
    std::filesystem::create_directories(oat_directory);
    const auto oat = oat_directory / (apk.stem().wstring() + L".odex");
    const auto copy = [](const std::filesystem::path& from, const std::filesystem::path& to) {
        if (!std::filesystem::is_regular_file(from))
            throw std::runtime_error("A verified app OAT generation is missing an artifact");
        std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing);
    };
    copy(cache.odex, oat);
    auto vdex = oat;
    vdex.replace_extension(L".vdex");
    copy(cache.vdex, vdex);
    copy(cache.tls_plan, std::filesystem::path(oat.wstring() + L".winand-tls.bin"));
    if (cache.translated_odex)
        copy(*cache.translated_odex, std::filesystem::path(oat.wstring() + L".winand-syscalls.elf"));
    if (cache.syscall_plan)
        copy(*cache.syscall_plan, std::filesystem::path(oat.wstring() + L".winand-syscalls.bin"));
    return oat;
}

struct PreparedAppOat {
    winand::runtime::AppOatCacheFiles files;
    std::filesystem::path selected_oat;
    bool cache_hit = false;
};

struct PendingAppOat {
    std::filesystem::path system;
    std::filesystem::path runtime_folder;
    std::filesystem::path cache_root;
    std::filesystem::path data_root;
    std::vector<std::filesystem::path> apk_paths;
};

std::optional<PreparedAppOat> PrepareAppOat(
    const std::filesystem::path& system,
    const std::filesystem::path& runtime_folder,
    const std::filesystem::path& cache_root,
    const std::filesystem::path& data_root,
    const std::vector<std::filesystem::path>& apk_paths,
    bool compile_on_cache_miss,
    bool publish_to_apk,
    const std::atomic_bool* cancelled = nullptr) {
    if (apk_paths.empty() || apk_paths.size() > 64)
        throw std::runtime_error("AOT preparation requires one to 64 ordered APK files");
    const auto art = system / L"apex/com.android.art/lib64/libart.so";
    const auto compiler = system / L"apex/com.android.art/bin/dex2oat64";
    const auto boot_image = system / L"framework/x86_64/boot.art";
    const auto marker = system / L".winand-aosp-system-image.sha256";
    for (const auto& input : {art, compiler, boot_image, marker})
        if (!std::filesystem::is_regular_file(input))
            throw std::runtime_error("The staged Android runtime is missing " + input.filename().string());

    std::string system_identity;
    {
        std::ifstream input(marker, std::ios::binary);
        system_identity.assign(std::istreambuf_iterator<char>(input), {});
        while (!system_identity.empty() &&
               (system_identity.back() == '\n' || system_identity.back() == '\r'))
            system_identity.pop_back();
    }
    if (system_identity.size() != 64) system_identity = winand::runtime::Sha256FileHex(marker);
    winand::runtime::AppOatCacheIdentity identity;
    for (const auto& apk : apk_paths) identity.apk_sha256.push_back(winand::runtime::Sha256FileHex(apk));
    std::vector<winand::runtime::AppOatDexInput> dex_inputs;
    dex_inputs.reserve(apk_paths.size());
    for (const auto& apk : apk_paths) {
        const auto guest_path = winand::runtime::HostPathToGuestPath(apk, data_root);
        if (!guest_path)
            throw std::runtime_error("Cannot map an APK source path into Android");
        dex_inputs.push_back({*guest_path, winand::runtime::ApkFileContainsDex(apk)});
    }
    const auto compiler_inputs = winand::runtime::BuildAppOatCompilerInputs(dex_inputs);
    identity.system_sha256 = system_identity;
    identity.boot_image_sha256 = winand::runtime::Sha256FileHex(boot_image);
    identity.runtime_sha256 = winand::runtime::Sha256FileHex(art);
    identity.compiler_sha256 = winand::runtime::Sha256FileHex(compiler);
    identity.compiler_options = L"x86_64;speed;" + compiler_inputs.class_loader_context +
        L";boot-image=x86_64/boot.art;winand-fs-tls=1;translator=5";
    identity.translator_version = 5;
    const auto key = winand::runtime::ComputeAppOatCacheKey(identity);
    const auto expected_oat = [&] {
        return apk_paths.front().parent_path() / L"oat" / L"x86_64" /
            (apk_paths.front().stem().wstring() + L".odex");
    };
    if (auto cached = winand::runtime::ValidateAppOatCacheGeneration(cache_root, key, identity)) {
        auto oat = publish_to_apk ? PublishAppOatForApk(*cached, apk_paths.front()) : expected_oat();
        return PreparedAppOat{*cached, std::move(oat), true};
    }
    if (!compile_on_cache_miss) return std::nullopt;

    std::filesystem::create_directories(cache_root);
    std::uint64_t nonce = 0;
    if (::BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&nonce), sizeof(nonce),
                          BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        throw std::runtime_error("Cannot create app OAT work directory name");
    const auto temporary = cache_root / (L".compile-" + std::to_wstring(nonce));
    std::filesystem::create_directory(temporary);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } cleanup{temporary};

    const auto guest_output = winand::runtime::HostPathToGuestPath(temporary / L"app.odex", data_root);
    const auto oat_path = apk_paths.front().parent_path() / L"oat" / L"x86_64" /
        (apk_paths.front().stem().wstring() + L".odex");
    const auto guest_oat = winand::runtime::HostPathToGuestPath(oat_path, data_root);
    if (!guest_output || !guest_oat)
        throw std::runtime_error("Cannot map app OAT compiler input and output paths into Android");
    std::wstring boot_error;
    auto boot_class_path = winand::runtime::BuildArtBootClassPath(system, true, boot_error);
    if (!boot_class_path)
        throw std::runtime_error(winand::encode_text(boot_error, winand::Encoding::Utf8));

    std::vector<std::wstring> compiler_arguments{
        L"--run-elf", system.wstring(), compiler.wstring(),
        std::to_wstring(14 + compiler_inputs.arguments.size()),
        L"/apex/com.android.art/bin/dex2oat64"};
    compiler_arguments.insert(compiler_arguments.end(),
        compiler_inputs.arguments.begin(), compiler_inputs.arguments.end());
    const std::vector<std::wstring> compiler_tail{
        L"--oat-file=" + *guest_output,
        L"--oat-location=" + *guest_oat,
        L"--boot-image=/system/framework/boot.art",
        L"--android-root=/system", L"--instruction-set=x86_64",
        L"--compiler-filter=speed", L"--class-loader-context=" + compiler_inputs.class_loader_context,
        L"--runtime-arg", L"-Xms64m", L"--runtime-arg", L"-Xmx512m",
        L"--runtime-arg", winand::decode_text(*boot_class_path),
        L"7", L"ANDROID_ROOT=/system", L"ANDROID_DATA=/data",
        L"ANDROID_ART_ROOT=/apex/com.android.art",
        L"WINAND_SYSTEM=" + system.wstring(), L"WINAND_DATA=" + data_root.wstring(),
        L"TMPDIR=/data/local/tmp"
        };
    compiler_arguments.insert(compiler_arguments.end(), compiler_tail.begin(), compiler_tail.end());
    if (::RunWindowsTool(runtime_folder / L"winand_aot_worker.exe", compiler_arguments,
                         30 * 60 * 1000, temporary / L"dex2oat.log", cancelled) != 0) {
        std::ifstream log(temporary / L"dex2oat.log", std::ios::binary);
        std::string details((std::istreambuf_iterator<char>(log)), {});
        if (details.size() > 16 * 1024) details.erase(0, details.size() - 16 * 1024);
        throw std::runtime_error("Android dex2oat64 failed to compile the application OAT; " +
            (details.empty() ? "guest compiler produced no diagnostics" : details));
    }

    const auto odex = temporary / L"app.odex";
    const auto vdex = temporary / L"app.vdex";
    if (!std::filesystem::is_regular_file(odex) || !std::filesystem::is_regular_file(vdex) ||
        std::filesystem::file_size(odex) == 0 || std::filesystem::file_size(vdex) == 0)
        throw std::runtime_error("dex2oat64 did not produce a complete ODEX/VDEX pair");
    const auto oatdump = system / L"apex/com.android.art/bin/oatdump";
    if (!std::filesystem::is_regular_file(oatdump))
        throw std::runtime_error("The staged Android runtime is missing oatdump");
    const auto oatdump_path = temporary / L"oatdump.txt";
    const auto guest_oatdump_path = winand::runtime::HostPathToGuestPath(oatdump_path, data_root);
    if (!guest_oatdump_path)
        throw std::runtime_error("Cannot map temporary oatdump output into Android");
    const auto oatdump_log = temporary / L"oatdump.log";
    if (::RunWindowsTool(runtime_folder / L"winand_aot_worker.exe",
            {L"--run-elf", system.wstring(), oatdump.wstring(), L"4",
             L"/apex/com.android.art/bin/oatdump",
             L"--oat-file=" + *guest_output,
             L"--output=" + *guest_oatdump_path, L"--dump-method-and-offset-as-json",
             L"6", L"ANDROID_ROOT=/system", L"ANDROID_DATA=/data",
             L"ANDROID_ART_ROOT=/apex/com.android.art",
             L"WINAND_SYSTEM=" + system.wstring(), L"WINAND_DATA=" + data_root.wstring(),
             L"TMPDIR=/data/local/tmp"}, 30 * 60 * 1000, oatdump_log, cancelled) != 0) {
        std::ifstream log(oatdump_log, std::ios::binary);
        std::string details((std::istreambuf_iterator<char>(log)), {});
        if (details.size() > 16 * 1024) details.erase(0, details.size() - 16 * 1024);
        throw std::runtime_error("Android oatdump failed to decode generated app ODEX" +
            (details.empty() ? std::string{} : "; " + details));
    }
    if (!std::filesystem::is_regular_file(oatdump_path) || std::filesystem::file_size(oatdump_path) == 0)
        throw std::runtime_error("Android oatdump did not produce method-range output");
    const auto preparation_log = temporary / L"native-prep.log";
    if (::RunWindowsTool(runtime_folder / L"winand_native_prep.exe",
            {L"aot-plan", odex.wstring(), L"--objdump",
             (runtime_folder / L"llvm-objdump.exe").wstring(), L"--oatdump", oatdump_path.wstring()},
            30 * 60 * 1000, preparation_log, cancelled) != 0) {
        std::ifstream log(preparation_log, std::ios::binary);
        std::string details((std::istreambuf_iterator<char>(log)), {});
        if (details.size() > 16 * 1024) details.erase(0, details.size() - 16 * 1024);
        throw std::runtime_error("Native translation planning failed for generated app ODEX" +
            (details.empty() ? std::string{} : "; " + details));
    }
    auto files = winand::runtime::PublishAppOatCacheGeneration(
        cache_root, key, identity, temporary);
    auto oat = publish_to_apk ? PublishAppOatForApk(files, apk_paths.front()) : expected_oat();
    return PreparedAppOat{files, std::move(oat), false};
}

int Fail(wchar_t* error, std::uint32_t capacity, std::wstring_view message, int code) {
    if (error && capacity) {
        const auto length = std::min<std::size_t>(capacity - 1, message.size());
        std::copy_n(message.data(), length, error);
        error[length] = L'\0';
    }
    return code;
}

class StartupAppLibraries {
public:
    ~StartupAppLibraries() {
        for (const auto& apk : temporary_apk_paths)
            winand::runtime::ClearDexSourceReadOnly(apk);
        if (directory.empty()) return;
        std::error_code ignored;
        std::filesystem::remove_all(directory, ignored);
    }

    void Extract(const WinAndGuestV1& guest, std::wstring_view package_id) {
        if (!guest.host_exe || !guest.packages || !guest.package_count) return;
        const winand::PackageFile host(guest.host_exe);
        const auto records = winand::expanded_packages(host.bytes());
        auto packages = winand::embedded_packages(host.bytes());
        if (packages.empty()) {
            packages.reserve(guest.package_count);
            for (std::uint32_t index = 0; index < guest.package_count; ++index) {
                const auto& package = guest.packages[index];
                if (!package.name || !package.data || !package.size)
                    throw std::runtime_error("A directly launched Android package is empty or unavailable");
                packages.push_back({package.name, {static_cast<const char*>(package.data),
                                                   static_cast<size_t>(package.size)}});
            }
        } else {
            if (packages.size() != guest.package_count)
                throw std::runtime_error("Embedded native libraries do not match the launch packages");
            for (size_t index = 0; index < packages.size(); ++index) {
                const auto& package = guest.packages[index];
                if (!package.name || package.name != packages[index].name ||
                    package.size != packages[index].bytes.size() || !package.data ||
                    std::memcmp(package.data, packages[index].bytes.data(), packages[index].bytes.size()) != 0)
                    throw std::runtime_error("Embedded native libraries do not match the launch packages");
            }
        }
        if (directory.empty()) CreateDirectory();
        std::vector<std::span<const char>> stable_apk_bytes;
        std::vector<std::filesystem::path> temporary_apk_sources;
        for (size_t index = 0; index < packages.size(); ++index) {
            if (packages[index].bytes.size() > 1024ull * 1024 * 1024)
                throw std::runtime_error("An embedded APK exceeds the 1 GiB launch limit");
            auto extension = std::filesystem::path(guest.packages[index].name).extension().wstring();
            std::ranges::transform(extension, extension.begin(), [](wchar_t character) {
                return character >= L'A' && character <= L'Z' ? character + (L'a' - L'A') : character;
            });
            if (extension == L".apk") {
                if (!package_id.empty() && !WinAndDataRoot().empty()) {
                    stable_apk_bytes.push_back(packages[index].bytes);
                    continue;
                }
                const auto path = directory / (L"package-" + std::to_wstring(index) + L".apk");
                Write(path, packages[index].bytes);
                winand::runtime::MarkDexSourceReadOnly(path);
                temporary_apk_paths.push_back(path);
                apk_paths.push_back(path);
            } else {
                const auto path = directory / (L"package-" + std::to_wstring(index) + L".apk");
                Write(path, packages[index].bytes);
            }
        }
        if (!stable_apk_bytes.empty()) {
            const auto stable = winand::runtime::PrepareAppDexSources(
                WinAndDataRoot(), package_id, stable_apk_bytes);
            apk_paths = stable.files;
        }
        if (records.empty()) return;
        constexpr std::string_view prefix = "lib/x86_64/";
        using Key = std::tuple<size_t, std::string_view, std::string_view>;
        std::map<Key, std::span<const char>> artifacts;
        std::set<std::wstring> names;
        std::vector<std::wstring> package_digests(packages.size());
        for (const auto& record : records) {
            if (!record.name.starts_with(".winand/prepared/")) continue;
            if (!artifacts.emplace(Key{record.package_index, record.container, record.name}, record.bytes).second)
                throw std::runtime_error("Duplicate embedded native artifact");
        }
        for (const auto& record : records) {
            if (!record.name.starts_with(prefix) || !record.name.ends_with(".so")) continue;
            const auto name = record.name.substr(prefix.size());
            if (name.size() <= 3 || name.find_first_not_of(
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_+.-") != name.npos ||
                record.bytes.size() > 256ull * 1024 * 1024)
                throw std::runtime_error("Invalid embedded native library name or size");
            auto filename = winand::decode_text(name);
            auto key = filename;
            for (auto& c : key) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
            if (!names.insert(key).second) throw std::runtime_error("Duplicate embedded native library name");
            if (ProvidedByBionic(name)) throw std::runtime_error("APK library conflicts with Bionic");
            const auto base = ".winand/prepared/" + std::string(record.name);
            const auto find = [&](std::string_view suffix) -> const std::span<const char>* {
                const auto path = base + std::string(suffix);
                const auto it = artifacts.find(Key{record.package_index, record.container, path});
                return it == artifacts.end() ? nullptr : &it->second;
            };
            const auto* tls = find(".winand-tls.bin");
            const auto* syscall = find(".winand-syscalls.bin");
            const auto* translated = find(".winand-syscalls.elf");
            if (!tls || !syscall)
                throw std::runtime_error("Missing embedded native plans. Rebuild the APK package.");
            if (syscall) {
                constexpr std::wstring_view hex = L"0123456789abcdef";
                if (syscall->size() < 120) throw std::runtime_error("Truncated embedded syscall plan");
                auto& digest = package_digests[record.package_index];
                if (digest.empty()) digest = TranslationDigest(packages[record.package_index].bytes);
                for (size_t i = 0; i < 32; ++i) {
                    const auto byte = static_cast<unsigned char>((*syscall)[56 + i]);
                    if (digest[2 * i] != hex[byte >> 4] || digest[2 * i + 1] != hex[byte & 15])
                        throw std::runtime_error("Embedded syscall plan does not match the APK");
                }
            }
            if (directory.empty()) CreateDirectory();
            const auto path = directory / filename;
            Write(path, record.bytes);
            Write(path.wstring() + L".winand-tls.bin", *tls);
            if (syscall) {
                Write(path.wstring() + L".winand-syscalls.bin", *syscall);
                if (translated)
                    Write(path.wstring() + L".winand-syscalls.elf", *translated);
            }
            paths.push_back(path);
        }
    }

    std::filesystem::path directory;
    std::vector<std::filesystem::path> paths;
    std::vector<std::filesystem::path> apk_paths;
    std::vector<std::filesystem::path> temporary_apk_paths;

private:
    void CreateDirectory() {
        const auto temp = std::filesystem::temp_directory_path();
        for (int attempt = 0; attempt < 16; ++attempt) {
            uint64_t nonce{};
            if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&nonce), sizeof(nonce),
                                BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
                throw std::runtime_error("Cannot generate app library directory name");
            auto candidate = temp / (L"winand-native-" + std::to_wstring(nonce));
            if (std::filesystem::create_directory(candidate)) {
                directory = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("Cannot create app library directory");
    }

    static void Write(const std::filesystem::path& path, std::span<const char> bytes) {
        std::ofstream output(path, std::ios::binary);
        output.exceptions(std::ios::failbit | std::ios::badbit);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        output.close();
    }
};

struct AndroidPackageIdentity {
    std::wstring package_id;
    std::wstring launcher_activity;
    std::wstring application_class;
    std::uint32_t application_theme = 0;
    std::uint32_t activity_theme = 0;
    std::uint32_t target_sdk_version = 0;
    std::vector<std::wstring> startup_initializers;
};

std::wstring ReadVersionString(const std::filesystem::path& executable, const wchar_t* name);

std::uint32_t ReadVersionNumber(const std::filesystem::path& executable, const wchar_t* name) {
    const auto value = ReadVersionString(executable, name);
    if (value.empty()) return 0;
    std::uint32_t result = 0;
    for (const auto character : value) {
        const auto digit = static_cast<std::uint32_t>(character - L'0');
        if (character < L'0' || character > L'9' || digit > 9 ||
            result > (UINT32_MAX - digit) / 10)
            return 0;
        result = result * 10 + digit;
    }
    return result;
}

std::wstring ReadVersionString(const std::filesystem::path& executable, const wchar_t* name) {
    DWORD ignored = 0;
    const DWORD size = ::GetFileVersionInfoSizeW(executable.c_str(), &ignored);
    if (!size) return {};
    if (size > 1024 * 1024)
        throw std::runtime_error("WinAnd executable version metadata exceeds 1 MiB");
    std::vector<char> bytes(size);
    if (!::GetFileVersionInfoW(executable.c_str(), 0, size, bytes.data()))
        throw std::runtime_error("Cannot read WinAnd executable version metadata");
    std::wstring query = L"\\StringFileInfo\\040904B0\\";
    query += name;
    wchar_t* value = nullptr;
    UINT length = 0;
    if (!::VerQueryValueW(bytes.data(), query.c_str(), reinterpret_cast<void**>(&value), &length) ||
        !value || !length)
        return {};
    return std::wstring(value);
}

bool ValidAndroidIdentifier(std::wstring_view value, bool allow_dollar) {
    if (value.empty() || value.size() > 1024) return false;
    return std::ranges::all_of(value, [allow_dollar](wchar_t character) {
        return (character >= L'a' && character <= L'z') ||
            (character >= L'A' && character <= L'Z') ||
            (character >= L'0' && character <= L'9') || character == L'_' ||
            character == L'.' || (allow_dollar && character == L'$');
    });
}

AndroidPackageIdentity ReadAndroidPackageIdentity(const wchar_t* executable,
                                                   const WinAndAppMetadataV1* supplied) {
    AndroidPackageIdentity identity;
    if (executable && *executable) {
        const std::filesystem::path path(executable);
        identity.package_id = ReadVersionString(path, L"PackageId");
        identity.launcher_activity = ReadVersionString(path, L"LauncherActivity");
        identity.application_class = ReadVersionString(path, L"ApplicationClass");
        identity.application_theme = ReadVersionNumber(path, L"ApplicationTheme");
        identity.activity_theme = ReadVersionNumber(path, L"ActivityTheme");
        identity.target_sdk_version = ReadVersionNumber(path, L"TargetSdkVersion");
        const auto initializer_count = ReadVersionNumber(path, L"StartupInitializerCount");
        if (initializer_count > 256)
            throw std::runtime_error("WinAnd executable declares too many AndroidX Startup initializers");
        for (std::uint32_t index = 0; index < initializer_count; ++index) {
            auto name = ReadVersionString(path, (L"StartupInitializer" + std::to_wstring(index)).c_str());
            if (!ValidAndroidIdentifier(name, true))
                throw std::runtime_error("Invalid AndroidX Startup initializer in WinAnd executable metadata");
            identity.startup_initializers.push_back(std::move(name));
        }
    }
    if (supplied) {
        const auto copy = [](const wchar_t* value) {
            if (!value) return std::wstring{};
            const auto length = ::wcsnlen(value, 1025);
            if (length > 1024)
                throw std::runtime_error("Android package metadata string exceeds 1024 characters");
            return std::wstring(value, length);
        };
        if (const auto value = copy(supplied->package_id); !value.empty()) identity.package_id = value;
        if (const auto value = copy(supplied->launcher_activity); !value.empty()) identity.launcher_activity = value;
        if (const auto value = copy(supplied->application_class); !value.empty()) identity.application_class = value;
        if (supplied->application_theme) identity.application_theme = supplied->application_theme;
        if (supplied->activity_theme) identity.activity_theme = supplied->activity_theme;
        if (supplied->target_sdk_version) identity.target_sdk_version = supplied->target_sdk_version;
    }
    if ((!identity.package_id.empty() && !ValidAndroidIdentifier(identity.package_id, false)) ||
        (!identity.launcher_activity.empty() && !ValidAndroidIdentifier(identity.launcher_activity, true)) ||
        (!identity.application_class.empty() && !ValidAndroidIdentifier(identity.application_class, true)))
        throw std::runtime_error("Invalid Android package identity in WinAnd executable metadata");
    return identity;
}

struct GuestJitTranslatorRegistration {
    bool installed = false;

    void Install() noexcept {
        winand_guest_jit_set_translator(
            winand::guest::TranslatePublishedGuestCodeToShadow);
        winand_guest_jit_set_control_flow_dispatcher(
            winand::guest::DispatchGuestControlFlow);
        installed = true;
    }

    ~GuestJitTranslatorRegistration() {
        if (installed) {
            winand_guest_jit_set_control_flow_dispatcher(nullptr);
            winand_guest_jit_set_translator(nullptr);
        }
    }
};

struct ArtSession {
    // Declared first so it is destroyed after the mapped ART/framework
    // libraries and their code-cache teardown have completed.
    GuestJitTranslatorRegistration jit_translator_registration;
    std::filesystem::path system;
    std::vector<std::filesystem::path> library_dirs;
    StartupAppLibraries app_libraries;
    std::unique_ptr<winand::runtime::AngleEglBridge> graphics_bridge;
    std::unique_ptr<ArtLibraries> libraries;
    std::unique_ptr<winand::runtime::JavaVmSession> vm;
    std::optional<WinAndSurfaceV1> surface;
    bool graphics_requested = false;
    bool direct = false;
    unsigned direct_failures = 0;
    unsigned hover_actions = 0;
    unsigned handled_hover_actions = 0;
    std::unique_ptr<winand::runtime::ArtSoftwareRenderer> software_renderer;
    std::unique_ptr<winand::runtime::ArtInputDispatcher> input_dispatcher;
    std::optional<PendingAppOat> pending_app_oat;
    // Kept alive for the process lifetime so the broker keeps this
    // instance registered as the running app (single-instance query).
    std::optional<winand::ipc::BrokerLease> single_instance_lease;
    std::shared_ptr<std::atomic_bool> app_oat_cancel;
    std::thread app_oat_worker;
    bool app_oat_worker_started = false;
    std::atomic<bool> host_wake_pending{false};
    std::atomic<bool> render_invalidated{false};
    bool frame_error_logged = false;
    bool first_frame_logged = false;
    std::uint64_t last_activity_frame_generation = 0;
    bool looper_error_logged = false;
    bool choreographer_error_logged = false;
    bool input_error_logged = false;
    bool frame_callback_started_logged = false;
    bool initial_looper_pump_skipped = false;
    bool main_looper_pump_started_logged = false;
    bool choreographer_probe_started_logged = false;
    bool choreographer_probe_completed_logged = false;
    bool software_renderer_started_logged = false;
    bool software_renderer_completed_logged = false;
    std::uint32_t input_dispatched_mask = 0;
    std::int64_t last_choreographer_frame_time_nanos = 0;
    std::uint64_t choreographer_frame_count = 0;
    bool choreographer_log_next_frame = false;
};

int WINAPI Start(const WinAndGuestV1* guest, void** session, wchar_t* error, std::uint32_t capacity) {
    if (!guest || !guest->host_exe || !guest->runtime_folder || !session)
        return Fail(error, capacity, L"Invalid ART bridge launch request.", ERROR_INVALID_PARAMETER);
    *session = nullptr;
    try {
        auto runtime = std::make_unique<ArtSession>();
        runtime->system = std::filesystem::path(guest->runtime_folder).parent_path() / L"system";
        std::wstring app_config_error;
        const auto config_override = ExplicitAppConfig();
        const auto app_config = winand::load_app_config(
            guest->host_exe, {}, &app_config_error, config_override);
        if (!app_config)
            return Fail(error, capacity, L"Cannot load app config:\n" + app_config_error,
                        ERROR_INVALID_DATA);
        static ScopedBionicEnvironment bionic_environment;
        bionic_environment.Publish(*app_config);
        const auto gc_collector = winand::runtime::GcCollectorFromAppConfig(*app_config);
        const char* gc_mode = !gc_collector ? nullptr :
            (*gc_collector == winand::runtime::AppGcCollector::cmc ? "CMC" : "CC");
        if (!::SetEnvironmentVariableA("WINAND_ART_GC_MODE", gc_mode))
            return Fail(error, capacity, L"Cannot configure the ART garbage collector mode.",
                        ::GetLastError());
        if (gc_collector) {
            RecordDiagnostic(L"runtime.gc.collector.selected", L"art.vm.startup", L"information",
                std::wstring(L"Selected ") + (*gc_collector == winand::runtime::AppGcCollector::cmc
                    ? L"CMC" : L"CC") + L" before ART load so boot-image collector metadata matches.");
        }
        const auto graphics_mode = winand::runtime::GraphicsModeFromAppConfig(*app_config);
        runtime->graphics_requested = graphics_mode == winand::runtime::AppGraphicsMode::gpu;
#ifndef WINAND_ANGLE_HWUI
        // This build has no ANGLE package compiled in; software rendering
        // is the only option regardless of config.
        runtime->graphics_requested = false;
#endif
        RecordDiagnostic(L"graphics.mode.selected", L"graphics.initialization", L"information",
            runtime->graphics_requested ? L"requested=gpu; HWUI pending"
                                        : L"requested=software; active=software");
        const auto& system = runtime->system;
        const auto app_identity = ReadAndroidPackageIdentity(guest->host_exe, guest->app_metadata);
        if (!app_identity.package_id.empty() && !app_identity.launcher_activity.empty()) {
            RecordDiagnostic(L"app.launch.metadata.loaded", L"app.launch.metadata", L"information",
                L"Read package " + app_identity.package_id + L", launcher " +
                app_identity.launcher_activity + L", application class " + app_identity.application_class +
                (guest->app_metadata
                    ? L", and Android manifest settings supplied by the direct package launch."
                    : L", and manifest runtime settings from the packaged EXE version resource."));
        } else {
            RecordDiagnostic(L"app.launch.metadata.missing", L"app.launch.metadata", L"warning",
                L"Neither the package launch metadata nor the executable version resource supplies a package ID and launcher Activity.");
        }
        // Single-instance query: ask the NT-namespace broker whether this
        // package is already running under this runtime. A hit focuses the
        // existing task (broker side) and this process exits without
        // booting a second VM. Fail-open: broker unavailable proceeds.
        if (!app_identity.package_id.empty()) {
            try {
                const std::filesystem::path runtime_folder(guest->runtime_folder);
                auto lease = winand::ipc::BrokerLease::Connect(runtime_folder,
                    runtime_folder / L"winandsys.exe");
                winand::ipc::DesktopRequestRecord query;
                query.kind = winand::ipc::DesktopRequestKind::QueryRunningTask;
                query.display_id = 0;
                const auto& package = app_identity.package_id;
                if (package.size() <= winand::ipc::desktop_transport_text_capacity) {
                    query.text_length = static_cast<uint32_t>(package.size());
                    std::copy(package.begin(), package.end(), query.text.begin());
                    auto& transport = lease.desktop_transport();
                    const auto sent = transport.SendRequest(query, 3000);
                    RecordDiagnostic(L"app.launch.single_instance_query", L"app.launch",
                        L"information",
                        L"Single-instance query for " + package + L" sent status=" +
                        std::to_wstring(static_cast<int>(sent)));
                    if (sent == winand::ipc::DesktopTransportResult::Success) {
                        winand::ipc::DesktopEventRecord reply;
                        const auto received = transport.ReceiveEvent(reply, 3000);
                        RecordDiagnostic(L"app.launch.single_instance_reply", L"app.launch",
                            L"information",
                            L"Single-instance reply status=" +
                            std::to_wstring(static_cast<int>(received)) +
                            L" kind=" + std::to_wstring(static_cast<int>(reply.kind)) +
                            L" win32=" + std::to_wstring(reply.status) +
                            L" task=" + std::to_wstring(reply.task_id));
                        if (received == winand::ipc::DesktopTransportResult::Success &&
                            reply.kind == winand::ipc::DesktopEventKind::TaskState &&
                            reply.status == ERROR_SUCCESS && reply.task_id) {
                            RecordDiagnostic(L"app.launch.already_running", L"app.launch",
                                L"information",
                                L"Package " + package +
                                L" is already running (task " +
                                std::to_wstring(reply.task_id) +
                                L"); focusing the existing instance instead of starting another.");
                            return Fail(error, capacity,
                                L"This app is already running; the existing window was focused.",
                                ERROR_ALREADY_EXISTS);
                        }
                        // Miss: announce ourselves as the running instance
                        // so later launches find us. The lease stays alive
                        // in the session; the broker removes the task when
                        // this process disconnects.
                        winand::ipc::DesktopRequestRecord registration;
                        registration.kind = winand::ipc::DesktopRequestKind::RegisterRunningTask;
                        registration.display_id = 0;
                        registration.text_length = query.text_length;
                        registration.text = query.text;
                        if (transport.SendRequest(registration, 3000) ==
                            winand::ipc::DesktopTransportResult::Success) {
                            winand::ipc::DesktopEventRecord announced;
                            if (transport.ReceiveEvent(announced, 3000) ==
                                    winand::ipc::DesktopTransportResult::Success &&
                                announced.task_id) {
                                // ERROR_ALREADY_EXISTS replies keep kind=Rejected
                                // (TaskState fill runs only on SUCCESS).
                                if (announced.status == ERROR_ALREADY_EXISTS) {
                                    RecordDiagnostic(L"app.launch.already_running", L"app.launch",
                                        L"information",
                                        L"Package " + package +
                                        L" was registered by another instance (task " +
                                        std::to_wstring(announced.task_id) +
                                        L") during launch; exiting.");
                                    return Fail(error, capacity,
                                        L"This app is already running; the existing window was focused.",
                                        ERROR_ALREADY_EXISTS);
                                }
                                if (announced.status == ERROR_SUCCESS) {
                                    RecordDiagnostic(L"app.launch.instance_registered", L"app.launch",
                                        L"information",
                                        L"Registered as the running instance of " + package +
                                        L" (task " + std::to_wstring(announced.task_id) + L").");
                                    runtime->single_instance_lease = std::move(lease);
                                }
                            }
                        }
                    }
                }
            } catch (const std::exception& failure) {
                RecordDiagnostic(L"app.launch.single_instance_query_failed", L"app.launch",
                    L"warning",
                    L"Single-instance broker query failed; continuing launch: " +
                    winand::decode_text(failure.what()));
            }
        }
        const auto android = BridgeDirectory() / L"android";
        const auto staged = system / L"apex/com.android.art/lib64/libart.so";
        const auto bundled = android / L"libart.so";
        const auto& art = std::filesystem::is_regular_file(bundled) ? bundled : staged;
        if (!std::filesystem::is_regular_file(art))
            return Fail(error, capacity, L"ART is missing. Expected the staged x86-64 library at:\n" +
                bundled.wstring() + L"\n" + staged.wstring(), ERROR_FILE_NOT_FOUND);

        auto selected = art;
        const wchar_t* stage = L"elf.loading";
        try {
            runtime->library_dirs = {
                android, staged.parent_path(), system / L"lib64"};
            if (std::filesystem::is_directory(system / L"apex")) {
                for (const auto& apex : std::filesystem::directory_iterator(system / L"apex")) {
                    if (apex.is_directory())
                        runtime->library_dirs.push_back(apex.path() / L"lib64");
                }
            }
            std::sort(runtime->library_dirs.begin() + 3, runtime->library_dirs.end());
            auto art_binary_plan = art;
            art_binary_plan += L".winand-tls.bin";
            const auto sanitizer = system / L"lib64/libclang_rt.ubsan_standalone-x86_64-android.so";
            auto ubsan_binary_plan = sanitizer;
            ubsan_binary_plan += L".winand-tls.bin";
            const bool ubsan_exists = std::filesystem::is_regular_file(sanitizer);
            if (!std::filesystem::is_regular_file(art_binary_plan) ||
                (ubsan_exists && !std::filesystem::is_regular_file(ubsan_binary_plan))) {
                const auto message = L"ART startup requires staged guest translation plans: " +
                    art_binary_plan.wstring() + L" and " + ubsan_binary_plan.wstring();
                RecordDiagnostic(L"art.translation.missing", L"art.vm.startup", L"error", message);
                return Fail(error, capacity, message, ERROR_FILE_NOT_FOUND);
            }
            runtime->graphics_bridge = std::make_unique<winand::runtime::AngleEglBridge>(
                BridgeDirectory() / L"angle");
            runtime->libraries = std::make_unique<ArtLibraries>(system, runtime->library_dirs,
                std::filesystem::path{}, nullptr, runtime->graphics_bridge.get(),
                runtime->graphics_requested, runtime->graphics_requested,
                winand::runtime::ElfWorkerLimitFromAppConfig(*app_config).value_or(
                    kMaximumElfWorkers));
            auto& libraries = *runtime->libraries;
            libraries.SetHostExe(guest->host_exe);
            const auto optimization = winand::runtime::OptimizationFromAppConfig(*app_config);
            // Background optimization can interfere with debugger-attached
            // sessions; apply the debugger policy before VM construction.
            const bool effective_aot = optimization.aot &&
                (optimization.aot_explicit || !::IsDebuggerPresent());
            const bool effective_jit = optimization.jit &&
                (optimization.jit_explicit || !::IsDebuggerPresent());
            if (effective_jit) {
                const auto message = L"ART JIT is not admitted: its code-cache entrypoints, "
                    L"runtime metadata, invalidation, and reclamation are not integrated "
                    L"with WUGE.";
                RecordDiagnostic(L"art.jit.rejected_by_wuge", L"art.vm.startup",
                    L"error", message);
                return Fail(error, capacity, message, ERROR_NOT_SUPPORTED);
            }
            // Install WUGE's translator before ART and framework ELF images
            // are mapped. It remains registered through session teardown.
            runtime->jit_translator_registration.Install();
            std::optional<std::future<std::optional<PreparedAppOat>>> app_oat_preflight;
            std::exception_ptr app_library_extraction_failure;
            const auto app_library_extraction_started = std::chrono::steady_clock::now();
            std::jthread app_library_extraction([&] {
                try {
                    runtime->app_libraries.Extract(*guest, app_identity.package_id);
                } catch (...) {
                    app_library_extraction_failure = std::current_exception();
                }
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - app_library_extraction_started).count();
                const bool succeeded = !app_library_extraction_failure;
                RecordDiagnostic(succeeded ? L"app.package.sources.prepared" : L"app.package.sources.failed",
                    L"app.package.startup", succeeded ? L"information" : L"warning",
                    std::wstring(succeeded ? L"Prepared APK and native-library sources in " :
                        L"APK and native-library source preparation failed after ") +
                    std::to_wstring(elapsed) + L" ms.");
                // Validate as soon as the APKs are stable, while the other thread
                // is still mapping the framework. Join before consuming the future.
                if (!succeeded) return;
                try {
                    if (effective_aot &&
                        !app_identity.package_id.empty() && !runtime->app_libraries.apk_paths.empty()) {
                        const auto cache_root = winand::runtime::ResolveAppOatCacheDirectory(
                            *app_config, WinAndDataRoot());
                        const auto apk_paths = runtime->app_libraries.apk_paths;
                        const auto data_root = WinAndDataRoot();
                        app_oat_preflight.emplace(std::async(std::launch::async,
                            [system, runtime_folder = std::filesystem::path(guest->runtime_folder),
                             cache_root, data_root, apk_paths] {
                                return PrepareAppOat(system, runtime_folder, cache_root, data_root,
                                    apk_paths, false, true);
                            }));
                        RecordDiagnostic(L"app.oat.cache.preflight.started", L"app.oat.generation",
                            L"information", L"Checking for a verified app OAT cache entry alongside ART startup.");
                    }
                } catch (const std::exception&) {
                    // The synchronous path below retries and reports the error.
                }
            });
            RecordDiagnostic(L"runtime.fast_paths.selected", L"art.vm.startup", L"information",
                L"fs_mode=guest_state_thunks; syscall_mode=fused_call+veh");
            libraries.LoadGuestUnwinder();
            SeedBuildProperties(system);
            std::wstring property_error;
            if (!winand::runtime::ConfigureBrokerServiceManager(property_error))
                throw std::runtime_error(winand::encode_text(property_error, winand::Encoding::Utf8));
            RecordDiagnostic(L"runtime.service_manager.mode", L"art.vm.startup", L"information",
                             L"servicemanager.installed=true; servicemanager.ready=true; Binder broker active");
            if (setenv("ANDROID_I18N_ROOT", "/apex/com.android.i18n", 0) != 0 ||
                             setenv("ANDROID_TZDATA_ROOT", "/apex/com.android.tzdata", 0) != 0)
                throw std::runtime_error("Cannot initialize the guest ICU environment");
            stage = L"art.initialization";
            RecordDiagnostic(L"art.initializers.started", stage, L"information",
                             L"Mapping ART and running ELF initializers", art.filename().wstring());
            const auto art_load_start = ::GetTickCount64();
            const auto& image = libraries.Load(art, false);
            std::fprintf(stderr, "[WinAnd ART] ART ELF load: %llu ms\n",
                static_cast<unsigned long long>(::GetTickCount64() - art_load_start));
            RecordDiagnostic(L"art.initializers.completed", L"art.initialization", L"information",
                             L"ART ELF initializers returned", art.filename().wstring());
            auto* create = image.FindFunction("JNI_CreateJavaVM");
            if (!create)
                return Fail(error, capacity, L"The staged ART library has no JNI_CreateJavaVM export.",
                            ERROR_PROC_NOT_FOUND);
            selected = system / L"lib64/libandroid_runtime.so";
            const auto module = selected.filename().wstring();
            // Actual relocation is the import check. Do not map all of ART
            // and the framework a second time just to audit imports.
            if (::GetEnvironmentVariableA("WINAND_ART_JDWP_CONNECT", nullptr, 0)) {
                for (const auto* agent : {"libopenjdkjvmti.so", "libjdwp.so", "libdt_socket.so", "libnpt.so"}) {
                    if (libraries.Find(agent).empty())
                        throw std::runtime_error("Missing staged ART debug library: " + std::string(agent));
                }
            }
            stage = L"framework.initialization";
            RecordDiagnostic(L"framework.initializers.started", stage, L"information",
                             L"Loading Android framework runtime", module);
            const auto framework_load_start = ::GetTickCount64();
            const auto& framework = libraries.Load(selected);
            std::fprintf(stderr, "[WinAnd ART] Framework ELF load: %llu ms\n",
                static_cast<unsigned long long>(::GetTickCount64() - framework_load_start));
            auto* register_framework = framework.FindFunction("registerFrameworkNatives");
            if (!register_framework)
                throw std::runtime_error("Missing registerFrameworkNatives export");
            auto** android_runtime_vm_slot = static_cast<void**>(framework.FindSymbol(
                "_ZN7android14AndroidRuntime7mJavaVME"));
            if (!android_runtime_vm_slot)
                throw std::runtime_error("Missing AndroidRuntime::mJavaVM in libandroid_runtime.so");
            RecordDiagnostic(L"framework.vm_slot.found", L"framework.initialization",
                             L"information", L"Resolved AndroidRuntime::mJavaVM for ART integration", module);
            RecordDiagnostic(L"framework.initializers.completed", stage, L"information",
                             L"Framework ELF initializers returned", module);
            app_library_extraction.join();
            if (app_library_extraction_failure)
                std::rethrow_exception(app_library_extraction_failure);
            stage = L"art.vm.startup";
            RecordDiagnostic(L"art.vm.started", stage, L"information", L"Calling JNI_CreateJavaVM");
            const winand::GuestGsTranslationScope gs;
            for (const auto& path : runtime->app_libraries.paths) {
                if (!libraries.Find(path.filename().string()).empty())
                    throw std::runtime_error("APK native library conflicts with a staged system library: " +
                                             path.filename().string());
            }
            if (!runtime->app_libraries.directory.empty()) {
                runtime->library_dirs.push_back(runtime->app_libraries.directory);
                libraries.AddAppRoot(runtime->app_libraries.directory);
            }
            if (!runtime->app_libraries.paths.empty()) {
                stage = L"app.native.startup";
                for (const auto& path : runtime->app_libraries.paths) {
                    selected = path;
                    libraries.Load(path);
                    RecordDiagnostic(L"app.native.loaded", stage, L"information",
                                     L"Mapped APK native library and ran ELF initializers", path.filename().wstring());
                }
                stage = L"art.vm.startup";
            }
            std::optional<winand::runtime::AppStartup> app_startup;
            std::optional<PreparedAppOat> startup_app_oat;

            if (effective_aot &&
                !app_identity.package_id.empty() && !runtime->app_libraries.apk_paths.empty()) {
                try {
                    libraries.RequireVerifiedAppOat();
                    const auto data_root = WinAndDataRoot();
                    const auto cache_root = winand::runtime::ResolveAppOatCacheDirectory(
                        *app_config, data_root);
                    startup_app_oat = app_oat_preflight
                        ? app_oat_preflight->get()
                        : PrepareAppOat(system, guest->runtime_folder, cache_root, data_root,
                            runtime->app_libraries.apk_paths, false, true);
                    if (startup_app_oat) {
                        if (kStockArtSupportsCompiledAppOat)
                            libraries.AllowVerifiedAppOat(startup_app_oat->selected_oat);
                        RecordDiagnostic(L"app.oat.cache.hit", L"app.oat.generation", L"information",
                            kStockArtSupportsCompiledAppOat
                                ? L"Verified the cached app OAT before ART startup; compiled app methods are enabled."
                                : L"Verified the cached app OAT; this build uses stock ART, so compiled app "
                                  L"methods remain disabled.",
                            startup_app_oat->selected_oat.wstring());
                        std::fprintf(stderr, "[WinAnd ART] App OAT cache hit; compiled app methods %s.\n",
                            kStockArtSupportsCompiledAppOat ? "are enabled" : "remain disabled");
                    } else {
                        runtime->pending_app_oat = PendingAppOat{system, guest->runtime_folder,
                            cache_root, data_root, runtime->app_libraries.apk_paths};
                        RecordDiagnostic(L"app.oat.cache.miss", L"app.oat.generation", L"information",
                            L"No valid app OAT cache entry was found; generation will run after the first "
                            L"Activity frame.");
                        std::fprintf(stderr, "[WinAnd ART] App OAT cache miss; generation is deferred until "
                            "after the first Activity frame.\n");
                    }
                } catch (const std::exception& failure) {
                    RecordDiagnostic(L"app.oat.generation.fallback", L"app.oat.generation", L"warning",
                        L"First-launch AOT preparation failed; the interpreter path remains active: " +
                        winand::decode_text(failure.what()));
                }
            }
            // JIT compilation storms make debugger-attached launches
            // unusably slow (framework init compiles at first use under
            // LLDB), and background AOT generation interferes with debug
            // sessions. Downgrade both defaults when a debugger is
            // attached, unless the config explicitly requested them.
            if (!app_identity.package_id.empty() && !app_identity.launcher_activity.empty() &&
                !runtime->app_libraries.apk_paths.empty()) {
                const auto optimized = runtime->app_libraries.directory / L"dexopt";
                const auto app_data = AppDataDirectory(app_identity.package_id);
                std::filesystem::create_directories(optimized);
                app_startup.emplace(winand::runtime::AppStartup{
                    runtime->app_libraries.apk_paths, optimized, runtime->app_libraries.directory, app_data,
                    app_identity.package_id, app_identity.launcher_activity, app_identity.application_class,
                    app_identity.application_theme, app_identity.activity_theme,
                    app_identity.target_sdk_version, app_identity.startup_initializers,
                    winand::runtime::ParallelGcThreadCountFromAppConfig(*app_config),
                    gc_collector,
                    startup_app_oat.has_value() && kStockArtSupportsCompiledAppOat,
                    effective_jit, optimization.jit_threshold});
            }
            bool context_created = false;
            bool activity_resumed = false;
            const auto result = winand::runtime::StartJavaVm(
                system, create, register_framework, android_runtime_vm_slot,
                app_startup ? &*app_startup : nullptr, runtime->graphics_requested,
                runtime->vm, context_created, activity_resumed);
            RecordDiagnostic(runtime->vm ? L"art.vm.created" : L"art.vm.failed", stage,
                             runtime->vm ? L"information" : L"error", result);
            if (runtime->vm && effective_jit)
                RecordDiagnostic(L"art.jit.enabled", L"art.vm.startup", L"information",
                    L"ART started with application JIT enabled for this ART build.");
            RecordDiagnostic(activity_resumed ? L"app.activity.resumed" : L"app.activity.unavailable",
                L"activity.launch", activity_resumed ? L"information" : L"warning", result);
            if (activity_resumed) {
                runtime->software_renderer = std::make_unique<winand::runtime::ArtSoftwareRenderer>();
                runtime->input_dispatcher = std::make_unique<winand::runtime::ArtInputDispatcher>();
            }
            if (!runtime->vm || !context_created)
                return Fail(error, capacity, result, ERROR_NOT_SUPPORTED);
            RecordDiagnostic(L"art.session.ready", L"art.vm.startup", L"information",
                L"ART, the system ContextImpl, and any instantiated APK launcher Activity are retained "
                L"for the native window session. The per-app graphics setting selects the renderer "
                L"reported by graphics.mode.selected.");
            *session = runtime.release();
            return 0;
        } catch (const std::exception& failure) {
            RecordDiagnostic(L"android.library.load.failed", stage, L"error",
                             winand::decode_text(failure.what()), selected.filename().wstring());
            return Fail(error, capacity, L"Android library could not be loaded:\n" + selected.wstring() + L"\n" +
                winand::decode_text(failure.what()), ERROR_NOT_SUPPORTED);
        }
    } catch (...) {
        return Fail(error, capacity, L"Unable to inspect the staged ART library.", ERROR_INVALID_DATA);
    }
}

void WINAPI Surface(void* opaque, const WinAndSurfaceV1* surface) {
    if (!opaque) return;
    auto& runtime = *static_cast<ArtSession*>(opaque);
    if (!surface) {
        if (runtime.direct && runtime.vm) {
            const winand::GuestFsScope fs;
            const winand::GuestGsTranslationScope gs;
            if (fs.active()) runtime.software_renderer->ReleaseSurface(*runtime.vm);
            runtime.graphics_bridge->BindComposition(nullptr);
            runtime.direct = false;
            runtime.direct_failures = 0;
        }
        runtime.surface.reset();
        return;
    }
    runtime.surface = *surface;
    // A new swap chain size needs a traversal even with an empty Android queue.
    runtime.render_invalidated.store(true, std::memory_order_release);
    if (!runtime.graphics_requested || !runtime.graphics_bridge || !surface->d3d11_device)
        return;
    std::wstring error;
    if (runtime.graphics_bridge->Initialize(
            static_cast<ID3D11Device*>(surface->d3d11_device), error)) {
        runtime.graphics_bridge->BindComposition(static_cast<IDXGISwapChain1*>(surface->dxgi_swap_chain));
        runtime.direct = true;
        runtime.direct_failures = 0;
        RecordDiagnostic(L"graphics.angle.bridge.initialized", L"graphics.initialization",
            L"information", L"ANGLE EGL is bound to the host D3D11 device. Starting HWUI.");
    } else {
        RecordDiagnostic(L"graphics.angle.bridge.failed", L"graphics.initialization",
            L"warning", error + L"; software rendering remains selected.");
    }
}

void WINAPI Activity(void*, WinAndActivityV1) {}
void WINAPI Input(void* opaque, const WinAndInputV1* input) {
    if (!opaque || !input) return;
    auto& runtime = *static_cast<ArtSession*>(opaque);
    if (!runtime.vm || !runtime.input_dispatcher) return;
    const winand::GuestFsScope fs;
    const winand::GuestGsTranslationScope gs;
    if (!fs.active()) return;
    std::wstring error;
    try {
        if (!runtime.input_dispatcher->Dispatch(*runtime.vm, *input, error)) {
            if (!runtime.input_error_logged) {
                RecordDiagnostic(L"app.input.failed", L"activity.input", L"warning", error);
                runtime.input_error_logged = true;
            }
            return;
        }
        const auto new_hover = runtime.input_dispatcher->hover_actions() & ~runtime.hover_actions;
        for (const unsigned hover : {9u, 7u, 10u}) {
            if (!(new_hover & (1u << hover))) continue;
            runtime.hover_actions |= 1u << hover;
            RecordDiagnostic(L"app.input.hover", L"activity.input", L"information",
                L"Dispatched mouse hover action=" + std::to_wstring(hover) + L".");
        }
        const auto handled = runtime.input_dispatcher->handled_hover_actions();
        if (handled & ~runtime.handled_hover_actions) {
            runtime.handled_hover_actions |= handled;
            RecordDiagnostic(L"app.input.hover.handled", L"activity.input", L"information",
                L"DecorView handled hover at (" + std::to_wstring(input->x) + L"," +
                std::to_wstring(input->y) + L").");
        }
        const auto input_kind = static_cast<std::uint32_t>(input->kind);
        const auto input_bit = input_kind < 32 ? std::uint32_t{1} << input_kind : 0;
        if (input->kind == WinAndInputKindV1::PointerButton) {
            RecordDiagnostic(L"app.input.button.transition", L"activity.input", L"information",
                L"button=" + std::to_wstring(input->value) + L" at (" +
                std::to_wstring(input->x) + L"," + std::to_wstring(input->y) + L").");
        }
        if (input_bit && !(runtime.input_dispatched_mask & input_bit)) {
            RecordDiagnostic(L"app.input.dispatched", L"activity.input", L"information",
                L"Win32 input kind " + std::to_wstring(input_kind) +
                L" at (" + std::to_wstring(input->x) + L"," + std::to_wstring(input->y) +
                L") value=" + std::to_wstring(input->value) +
                (runtime.input_dispatcher->last_used_view_root_raw_dispatch()
                    ? L" via ViewRootImpl.processRawInputEvent"
                    : L" via Android input dispatch") +
                L" without a Java exception; "
                L"dispatched=" + (runtime.input_dispatcher->last_event_dispatched()
                    ? std::wstring(L"true") : std::wstring(L"false")) + L".");
            runtime.input_dispatched_mask |= input_bit;
        }
        runtime.input_error_logged = false;
        runtime.render_invalidated.store(true, std::memory_order_release);
        runtime.choreographer_log_next_frame = true;
    } catch (const std::exception& failure) {
        if (!runtime.input_error_logged) {
            RecordDiagnostic(L"app.input.failed", L"activity.input", L"error",
                             winand::decode_text(failure.what()));
            runtime.input_error_logged = true;
        }
    } catch (...) {
        if (!runtime.input_error_logged) {
            RecordDiagnostic(L"app.input.failed", L"activity.input", L"error",
                             L"Unknown failure while dispatching Android input.");
            runtime.input_error_logged = true;
        }
    }
}
int WINAPI Frame(void* opaque, WinAndFrameV1* frame) {
    if (frame) *frame = {};
    if (!opaque || !frame) return ERROR_INVALID_PARAMETER;
    auto& runtime = *static_cast<ArtSession*>(opaque);
    if (!runtime.surface || !runtime.vm || !runtime.software_renderer)
        return ERROR_INVALID_STATE;
    if (!runtime.frame_callback_started_logged) {
        RecordDiagnostic(L"app.frame.callback.started", L"activity.render", L"information",
            L"The Android frame callback entered with an attached surface.");
        runtime.frame_callback_started_logged = true;
    }
    const winand::GuestFsScope fs;
    const winand::GuestGsTranslationScope gs;
    if (!fs.active()) return ERROR_NOT_SUPPORTED;
    winand::runtime::SoftwareFrame software_frame;
    std::wstring render_error;
    try {
        runtime.render_invalidated.exchange(false, std::memory_order_acq_rel);
        // The first software render skips the blocking Looper pump so it can
        // attach and present a bitmap before waiting for Android's next message.
        const bool skip_initial_looper_pump = !runtime.initial_looper_pump_skipped;
        runtime.initial_looper_pump_skipped = true;
        if (!skip_initial_looper_pump && !runtime.main_looper_pump_started_logged) {
            RecordDiagnostic(L"app.main_looper.pump.started", L"activity.lifecycle", L"information",
                L"The Android main Looper pump is entering its first loopOnce call.");
            runtime.main_looper_pump_started_logged = true;
        }
        // Pump even when invalidated: input dispatch and resize only take
        // visual effect when Choreographer traverses during the pump.
        // Skipping it on invalidated frames left the view tree stale.
        const bool pumped = skip_initial_looper_pump || runtime.vm->PumpMainLooper(render_error);
        if (!pumped) {
            if (!runtime.looper_error_logged) {
                RecordDiagnostic(L"app.main_looper.dispatch.failed", L"activity.lifecycle", L"error",
                    render_error.empty()
                        ? L"Android's main Looper stopped or raised an exception while dispatching a frame tick."
                        : render_error);
                runtime.looper_error_logged = true;
            }
        }
        if (!runtime.choreographer_probe_started_logged) {
            RecordDiagnostic(L"app.choreographer.probe.started", L"activity.vsync", L"information",
                L"The Choreographer frame-time diagnostic is starting.");
            runtime.choreographer_probe_started_logged = true;
        }
        std::int64_t choreographer_frame_time_nanos = 0;
        const bool has_choreographer_frame = runtime.vm->ReadChoreographerFrameTimeNanos(
            choreographer_frame_time_nanos, render_error);
        if (!runtime.choreographer_probe_completed_logged) {
            RecordDiagnostic(L"app.choreographer.probe.completed", L"activity.vsync", L"information",
                has_choreographer_frame
                    ? L"The Choreographer frame-time diagnostic returned successfully."
                    : L"The Choreographer frame-time diagnostic returned without a timestamp.");
            runtime.choreographer_probe_completed_logged = true;
        }
        if (has_choreographer_frame) {
            runtime.choreographer_error_logged = false;
            if (choreographer_frame_time_nanos > runtime.last_choreographer_frame_time_nanos) {
                runtime.last_choreographer_frame_time_nanos = choreographer_frame_time_nanos;
                ++runtime.choreographer_frame_count;
                if (runtime.choreographer_frame_count <= 3 ||
                    runtime.choreographer_frame_count % 60 == 0 ||
                    runtime.choreographer_log_next_frame) {
                    RecordDiagnostic(L"app.choreographer.do_frame", L"activity.vsync", L"information",
                        L"Choreographer completed doFrame sequence " +
                        std::to_wstring(runtime.choreographer_frame_count) +
                        L" at frameTimeNanos=" +
                        std::to_wstring(choreographer_frame_time_nanos) +
                        (runtime.choreographer_log_next_frame ? L" after input." : L"."));
                    runtime.choreographer_log_next_frame = false;
                }
            }
        } else if (!runtime.choreographer_error_logged) {
            RecordDiagnostic(L"app.choreographer.diagnostics.unavailable", L"activity.vsync",
                L"warning", render_error);
            runtime.choreographer_error_logged = true;
        }
        // The pump above already drained queued input and ran traversal for
        // this call, so a pending host wake needs no separate empty frame:
        // fall through and redraw whenever a surface is attached. (The
        // wake flag is still consumed here for bookkeeping.)
        runtime.host_wake_pending.exchange(false, std::memory_order_acq_rel);
        render_error.clear();
        if (runtime.direct) {
            const auto before = runtime.graphics_bridge->swaps();
            std::uint32_t drawn_width = 0;
            std::uint32_t drawn_height = 0;
            const bool drawn = runtime.software_renderer->DrawHardware(*runtime.vm,
                runtime.surface->width, runtime.surface->height,
                drawn_width, drawn_height, render_error);
            if (drawn && runtime.graphics_bridge->WaitForSwap(before, std::chrono::milliseconds(500))) {
                runtime.direct_failures = 0;
                // Report the size actually rendered (may lag the requested
                // size while a resize drag settles; the host drops
                // stale-size frames instead of presenting them offset).
                *frame = {nullptr, 0, drawn_width, drawn_height, 0,
                          WinAndPixelFormatV1::CompositionBackBuffer};
                RecordDiagnostic(L"app.frame.rendered", L"activity.render", L"information",
                    L"HWUI direct frame " + std::to_wstring(runtime.graphics_bridge->swaps()) +
                    L" at " + std::to_wstring(drawn_width) + L"x" +
                    std::to_wstring(drawn_height) +
                    L" readbacks=" + std::to_wstring(runtime.graphics_bridge->readbacks()) +
                    L"; Activity generation " + std::to_wstring(runtime.vm->activity_generation()) +
                    L"; doFrameCount=" + std::to_wstring(runtime.choreographer_frame_count) +
                    L"; frameTimeNanos=" +
                    std::to_wstring(runtime.last_choreographer_frame_time_nanos) + L".");
                return 0;
            }
            // A single missed swap (common right after a resize, while HWUI
            // recreates its EGL surface) must not permanently downgrade to
            // software. Release the surface so the next attempt recreates
            // it, and only give up after consecutive failures.
            RecordDiagnostic(L"graphics.hwui.failed", L"activity.render", L"warning",
                L"No HWUI swap. " + render_error);
            runtime.software_renderer->ReleaseSurface(*runtime.vm);
            if (++runtime.direct_failures >= 3) {
                RecordDiagnostic(L"graphics.hwui.disabled", L"activity.render", L"warning",
                    L"HWUI direct rendering disabled after consecutive swap failures; "
                    L"software rendering remains selected.");
                runtime.direct = false;
                runtime.direct_failures = 0;
            }
        }
        if (!runtime.software_renderer_started_logged) {
            RecordDiagnostic(L"app.software_renderer.started", L"activity.render", L"information",
                L"The software renderer is starting its first Activity draw.");
            runtime.software_renderer_started_logged = true;
        }
        const bool rendered = runtime.software_renderer->Render(*runtime.vm, runtime.surface->width,
                runtime.surface->height, software_frame, render_error);
        if (!runtime.software_renderer_completed_logged) {
            RecordDiagnostic(L"app.software_renderer.completed", L"activity.render", L"information",
                rendered ? L"The software renderer returned from its first Activity draw."
                         : L"The software renderer rejected its first Activity draw.");
            runtime.software_renderer_completed_logged = true;
        }
        if (!rendered) {
            if (!runtime.frame_error_logged) {
                RecordDiagnostic(L"app.frame.failed", L"activity.render", L"error", render_error);
                runtime.frame_error_logged = true;
            }
            return 0;
        }
    } catch (const std::exception& failure) {
        if (!runtime.frame_error_logged) {
            RecordDiagnostic(L"app.frame.failed", L"activity.render", L"error",
                             winand::decode_text(failure.what()));
            runtime.frame_error_logged = true;
        }
        return 0;
    } catch (...) {
        if (!runtime.frame_error_logged) {
            RecordDiagnostic(L"app.frame.failed", L"activity.render", L"error",
                             L"Unknown failure while rendering the Android Activity.");
            runtime.frame_error_logged = true;
        }
        return 0;
    }
    // The detached software fallback can defer its first frame until Android
    // marks the DecorView attached.
    if (!software_frame.pixels || !software_frame.byte_count ||
        !software_frame.width || !software_frame.height) {
        return 0;
    }
    frame->pixels = software_frame.pixels;
    frame->byte_count = software_frame.byte_count;
    frame->width = software_frame.width;
    frame->height = software_frame.height;
    frame->row_bytes = software_frame.row_bytes;
    frame->format = WinAndPixelFormatV1::Bgra8;
    const auto generation = runtime.vm->activity_generation();
    if (generation != runtime.last_activity_frame_generation) {
        const auto fingerprint = SoftwareFrameFingerprint(software_frame);
        RecordDiagnostic(L"app.activity.frame.presented", L"activity.render", L"information",
            L"Produced a software frame for Activity generation " +
            std::to_wstring(generation) + L"; fingerprint=" +
            std::to_wstring(fingerprint) + L"; doFrameCount=" +
            std::to_wstring(runtime.choreographer_frame_count) +
            L"; frameTimeNanos=" +
            std::to_wstring(runtime.last_choreographer_frame_time_nanos) + L".");
        runtime.last_activity_frame_generation = generation;
    }
    if (!runtime.first_frame_logged) {
        const auto pixel_count = software_frame.byte_count / sizeof(std::uint32_t);
        const auto corner_rgb = software_frame.pixels[0] & UINT32_C(0x00ffffff);
        std::uint64_t non_black_pixels = 0;
        std::uint64_t pixels_different_from_corner = 0;
        for (std::uint64_t index = 0; index < pixel_count; ++index) {
            const auto rgb = software_frame.pixels[index] & UINT32_C(0x00ffffff);
            non_black_pixels += rgb != 0;
            pixels_different_from_corner += rgb != corner_rgb;
        }
        RecordDiagnostic(L"app.frame.rendered", L"activity.render", L"information",
            L"Rendered the Android Activity through the software fallback at " +
            std::to_wstring(frame->width) + L"x" + std::to_wstring(frame->height) +
            L"; the frame is uploaded to the Win32 D3D swap chain; non-black pixels=" +
            std::to_wstring(non_black_pixels) + L"/" + std::to_wstring(pixel_count) +
            L", pixels differing from corner color=" +
            std::to_wstring(pixels_different_from_corner) + L".");
        runtime.first_frame_logged = true;
        if (runtime.pending_app_oat && !runtime.app_oat_worker_started) {
            runtime.app_oat_worker_started = true;
            auto pending = std::move(*runtime.pending_app_oat);
            runtime.pending_app_oat.reset();
            runtime.app_oat_cancel = std::make_shared<std::atomic_bool>(false);
            const auto cancelled = runtime.app_oat_cancel;
            try {
                runtime.app_oat_worker = std::thread([pending = std::move(pending), cancelled] {
                    try {
                        const auto preparation_started = std::chrono::steady_clock::now();
                        const auto prepared = PrepareAppOat(pending.system, pending.runtime_folder,
                            pending.cache_root, pending.data_root, pending.apk_paths, true, false,
                            cancelled.get());
                        if (!prepared)
                            throw std::runtime_error("App OAT preparation returned no cache generation");
                        const auto preparation_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - preparation_started).count();
                        RecordDiagnostic(prepared->cache_hit ? L"app.oat.cache.hit" : L"app.oat.cache.generated",
                            L"app.oat.generation", L"information",
                            L"Verified app OAT cache in " + std::to_wstring(preparation_elapsed) +
                            L" ms; cache=" + (prepared->cache_hit ? L"hit; " : L"generated; ") +
                            prepared->selected_oat.wstring());
                        std::fprintf(stderr, "[WinAnd ART] Deferred app OAT verification completed in %lld ms; cache=%s\n",
                            static_cast<long long>(preparation_elapsed),
                            prepared->cache_hit ? "hit" : "generated");
                    } catch (const std::exception& failure) {
                        if (cancelled->load(std::memory_order_acquire)) return;
                        RecordDiagnostic(L"app.oat.generation.fallback", L"app.oat.generation", L"warning",
                            L"Background first-launch AOT preparation failed; the running interpreter session "
                            L"continues: " + winand::decode_text(failure.what()));
                        std::fprintf(stderr, "[WinAnd ART] Deferred app OAT preparation failed: %s\n",
                            failure.what());
                    } catch (...) {
                        if (cancelled->load(std::memory_order_acquire)) return;
                        RecordDiagnostic(L"app.oat.generation.fallback", L"app.oat.generation", L"warning",
                            L"Background first-launch AOT preparation failed with an unknown error.");
                        std::fprintf(stderr, "[WinAnd ART] Deferred app OAT preparation failed unexpectedly.\n");
                    }
                    std::fflush(stderr);
                });
            } catch (const std::exception& failure) {
                runtime.app_oat_cancel.reset();
                RecordDiagnostic(L"app.oat.generation.fallback", L"app.oat.generation", L"warning",
                    L"Could not start background first-launch AOT preparation; the running interpreter "
                    L"session continues: " + winand::decode_text(failure.what()));
            }
        }
    }
    runtime.frame_error_logged = false;
    return 0;
}

void WINAPI Stop(void* opaque) {
    if (!opaque) return;
    std::unique_ptr<ArtSession> runtime(static_cast<ArtSession*>(opaque));
    if (runtime->app_oat_cancel)
        runtime->app_oat_cancel->store(true, std::memory_order_release);
    if (runtime->app_oat_worker.joinable()) runtime->app_oat_worker.join();
    const winand::GuestFsScope fs;
    const winand::GuestGsTranslationScope gs;
    if (runtime->vm) {
        if (runtime->software_renderer)
            runtime->software_renderer->Reset(*runtime->vm);
        runtime->software_renderer.reset();
        const auto result = runtime->vm->Destroy();
        std::fprintf(stderr, "[WinAnd ART] DestroyJavaVM: %d\n", result);
        std::fflush(stderr);
    }
    if (fs.active()) winand_cleanup_guest_thread();
}

void WINAPI Wake(void* opaque) {
    if (!opaque) return;
    auto& runtime = *static_cast<ArtSession*>(opaque);
    if (!runtime.vm) return;
    runtime.host_wake_pending.store(true, std::memory_order_release);
    std::wstring error;
    if (!runtime.vm->WakeMainLooper(error)) {
        RecordDiagnostic(L"app.main_looper.wake.failed", L"activity.input", L"warning",
                         error.empty() ? L"The Android main Looper wake failed." : std::move(error));
    }
}

const WinAndAndroidEngineV1 engine{sizeof(engine), Start, Surface, Activity, Input, Frame, Stop};
const WinAndAndroidEngineV2 engine_v2{sizeof(engine_v2), &engine, Wake};

} // namespace

extern "C" __declspec(dllexport) const WinAndAndroidEngineV1* WINAPI WinAndGetAndroidEngineV1() {
    return &engine;
}

extern "C" __declspec(dllexport) const WinAndAndroidEngineV2* WINAPI WinAndGetAndroidEngineV2() {
    return &engine_v2;
}

extern "C" __declspec(dllexport) int WINAPI WinAndRunGuestElfProcessV1(
    const wchar_t* system_root, const wchar_t* executable_path,
    std::uint32_t argument_count, const wchar_t* const* arguments,
    std::uint32_t environment_count, const wchar_t* const* environment,
    wchar_t* error, std::uint32_t error_capacity) {
    try {
        if (!system_root || !*system_root || !executable_path || !*executable_path ||
            !argument_count || argument_count > 4096 || !arguments || environment_count > 32768 ||
            (environment_count && !environment))
            return Fail(error, error_capacity, L"Invalid Android guest ELF process request.",
                        ERROR_INVALID_PARAMETER);
        const std::filesystem::path system(system_root);
        const std::filesystem::path executable(executable_path);
        std::vector<std::filesystem::path> dirs{BridgeDirectory() / L"android",
            system / L"lib64"};
        const auto apex_root = system / L"apex";
        if (std::filesystem::is_directory(apex_root)) {
            for (const auto& apex : std::filesystem::directory_iterator(apex_root))
                if (apex.is_directory()) dirs.push_back(apex.path() / L"lib64");
        }
        std::sort(dirs.begin() + 1, dirs.end());
        std::vector<std::string> guest_arguments;
        std::vector<std::string> guest_environment;
        guest_arguments.reserve(argument_count);
        guest_environment.reserve(environment_count);
        for (std::uint32_t index = 0; index < argument_count; ++index) {
            if (!arguments[index] || ::wcsnlen(arguments[index], 1024 * 1024) >= 1024 * 1024)
                return Fail(error, error_capacity, L"Invalid or oversized Android guest argv entry.",
                            ERROR_INVALID_PARAMETER);
            guest_arguments.push_back(winand::encode_text(arguments[index], winand::Encoding::Utf8));
        }
        for (std::uint32_t index = 0; index < environment_count; ++index) {
            if (!environment[index] || ::wcsnlen(environment[index], 1024 * 1024) >= 1024 * 1024)
                return Fail(error, error_capacity, L"Invalid or oversized Android guest environment entry.",
                            ERROR_INVALID_PARAMETER);
            guest_environment.push_back(winand::encode_text(environment[index], winand::Encoding::Utf8));
        }
        ArtLibraries libraries(system, dirs, {}, nullptr, nullptr, false, true);
        libraries.LoadGuestUnwinder();
        std::wstring start_error;
        if (!libraries.RunGuestExecutable(executable, guest_arguments, guest_environment, start_error))
            return Fail(error, error_capacity, start_error, ERROR_INVALID_DATA);
        return ERROR_PROCESS_ABORTED;
    } catch (const std::exception& exception) {
        return Fail(error, error_capacity,
            winand::decode_text(exception.what()), ERROR_INVALID_DATA);
    }
}

// Captures post-relocation, pre-initializer snapshots at canonical arena
// bases and writes them as bundle file(s). Two modes:
// - framework_output != nullptr: (re)capture the framework graph (and, when
//   app_lib_count > 0, the APK libraries in the disjoint app arena with TLS
//   IDs continuing the framework sequence) and write both bundles.
// - framework_output == nullptr (app_lib_count > 0 only): restore the
//   generated system/framework-bundle.bin captured at build time and
//   capture ONLY the APK libraries. The framework graph is never recaptured
//   per app; if the generated bundle is unavailable or stale, capture fails
//   and the caller falls back to pristine loading.
extern "C" __declspec(dllexport) int WINAPI WinAndCaptureBundleV1(
    const wchar_t* system_root,
    const wchar_t* framework_output,
    const wchar_t* app_output,
    std::uint32_t app_lib_count, const wchar_t* const* app_lib_paths,
    wchar_t* error, std::uint32_t error_capacity) {
    try {
        const bool restore_existing_framework =
            app_lib_count > 0 && framework_output == nullptr;
        if (!system_root || !*system_root ||
            (!restore_existing_framework &&
             (!framework_output || !*framework_output)) ||
            (app_lib_count && (!app_output || !*app_output || !app_lib_paths)) ||
            app_lib_count > 4096)
            return Fail(error, error_capacity, L"Invalid bundle capture request.",
                        ERROR_INVALID_PARAMETER);
        const std::filesystem::path system(system_root);
        const auto android = BridgeDirectory() / L"android";
        const auto staged_art = system / L"apex/com.android.art/lib64/libart.so";
        const auto bundled_art = android / L"libart.so";
        const auto& art = std::filesystem::is_regular_file(bundled_art)
            ? bundled_art : staged_art;
        if (!std::filesystem::is_regular_file(art))
            return Fail(error, error_capacity,
                L"ART is missing for bundle capture.", ERROR_FILE_NOT_FOUND);
        std::vector<std::filesystem::path> dirs{android, staged_art.parent_path(),
            system / L"lib64"};
        if (std::filesystem::is_directory(system / L"apex")) {
            for (const auto& apex : std::filesystem::directory_iterator(system / L"apex"))
                if (apex.is_directory()) dirs.push_back(apex.path() / L"lib64");
        }
        std::sort(dirs.begin() + 3, dirs.end());

        ArtLibraries::SnapshotSink sink;
        // App-only mode: no sink at construction, so the generated framework
        // bundle opens and restores normally; the sink attaches afterwards
        // for the APK libraries only.
        std::unique_ptr<ArtLibraries> libraries_owner;
        if (restore_existing_framework) {
            libraries_owner.reset(new ArtLibraries(system, dirs, {},
                nullptr, nullptr, false, true, 1, nullptr));
        } else {
            libraries_owner.reset(new ArtLibraries(system, dirs, {},
                nullptr, nullptr, false, true, 1, &sink));
        }
        ArtLibraries& libraries = *libraries_owner;
        const auto align_up = [](std::uint64_t value) {
            return (value + 64 * 1024 - 1) / (64 * 1024) * (64 * 1024);
        };
        const auto build_bundle = [&](std::uint64_t canonical_base,
                                      std::uint64_t arena_size,
                                      const std::vector<std::filesystem::path>& order) {
            winand::elf::BundleData data;
            data.canonical_base = canonical_base;
            data.arena_size = arena_size;
            for (const auto& path : order) {
                winand::elf::BundleImage image;
                image.name = path.filename().string();
                image.guest_path = sink.guest_paths.at(path);
                image.original_sha256 = sink.original_hashes.at(path);
                image.canonical_offset = sink.canonical_offsets.at(path);
                image.dependencies = sink.dependencies.at(path);
                image.uses_bionic = sink.uses_bionic.at(path);
                image.capture = sink.captures.at(path);
                image.tls_module_id = image.capture.tls_module_id;
                image.snapshot_sha256 = winand::elf::BundleSha256(
                    std::span<const char>(image.capture.segment_bytes));
                data.images.push_back(std::move(image));
            }
            return data;
        };

        if (restore_existing_framework) {
            // Restore the staging-time framework bundle (construct only, no
            // initializers) so app captures continue its TLS sequence. The
            // framework graph is never recaptured per app.
            libraries.SetSuppressBundleInitializers(true);
            libraries.LoadGuestUnwinder();
            libraries.Load(art, false); // ensures eager restore has run
            if (!libraries.FrameworkBundleRestored())
                return Fail(error, error_capacity,
                    L"The generated framework bundle is unavailable or stale; "
                    L"build WinAndSys framework capture before app capture.",
                    ERROR_FILE_NOT_FOUND);
            sink.canonical_base = winand::elf::kAppBundleCanonicalBase;
            sink.cursor = 0;
            libraries.SetSnapshotSink(&sink);
            for (std::uint32_t i = 0; i < app_lib_count; ++i) {
                if (!app_lib_paths[i] || !*app_lib_paths[i])
                    return Fail(error, error_capacity, L"Invalid app library path.",
                                ERROR_INVALID_PARAMETER);
                libraries.Load(std::filesystem::path(app_lib_paths[i]));
            }
            std::wstring bundle_error;
            const auto data = build_bundle(winand::elf::kAppBundleCanonicalBase,
                                           align_up(sink.cursor),
                                           sink.construction_order);
            if (!winand::elf::WriteFrameworkBundle(data, app_output, bundle_error))
                return Fail(error, error_capacity, bundle_error, ERROR_WRITE_FAULT);
            return ERROR_SUCCESS;
        }

        libraries.LoadGuestUnwinder();
        libraries.Load(art, false);
        const auto framework_runtime = system / L"lib64/libandroid_runtime.so";
        if (!std::filesystem::is_regular_file(framework_runtime))
            return Fail(error, error_capacity,
                L"libandroid_runtime.so is missing for bundle capture.",
                ERROR_FILE_NOT_FOUND);
        libraries.Load(framework_runtime);
        // Libraries ART/framework dlopen during VM init (observed order).
        // Capturing them in first-load order keeps frozen TLS IDs valid at
        // restore; any drift (missing file, changed order) degrades to
        // pristine loading per image at runtime.
        static constexpr const char* kLazyFrameworkLibraries[] = {
            "libartpalette-system.so", "libtombstoned_client.so",
            "libcom.android.tethering.connectivity_native.so",
            "android.hardware.power-V7-ndk.so", "android.hardware.power@1.0.so",
            "android.hardware.power@1.1.so", "android.hardware.power@1.2.so",
            "android.hardware.power@1.3.so", "android.os.flags-aconfig-cc.so",
            "dynamic_instrumentation_manager_aidl-cpp.so", "libactivitymanager_aidl.so",
            "libandroid.so", "libpowermanager.so", "libxml2.so",
            "android.media.audio-aconfig-cc.so", "libaaudio.so",
            "libaaudio_internal_builder.so", "libaaudio_internal_legacy.so",
            "libamidi.so", "libcamera2ndk.so", "hwui_flags_cc_lib.so",
            "libjnigraphics.so", "liblog.so", "libnativehelper.so",
            "libnativewindow.so", "libOpenMAXAL.so", "libstagefright_http_support.so",
            "libwilhelm.so", "libOpenSLES.so", "android.hardware.renderscript@1.0.so",
            "libRS.so", "libutilscallstack.so", "libstdc++.so",
            "libwebviewchromium_plat_support.so", "libz.so", "libicu_jni.so",
            "libandroidio.so", "libjavacore.so", "libopenjdkjvm.so", "libopenjdk.so",
            "libssl.so", "libjavacrypto.so", "libstats_jni.so",
        };
        for (const auto* name : kLazyFrameworkLibraries) {
            const auto path = libraries.Find(name);
            if (path.empty() || sink.captures.contains(path)) continue;
            try {
                libraries.Load(path);
            } catch (const std::exception& failure) {
                std::fprintf(stderr, "[WinAnd bundle] capture extra %s failed: %s\n",
                    name, failure.what());
                std::fflush(stderr);
            } catch (...) {}
        }
        const std::vector<std::filesystem::path> framework_order =
            sink.construction_order;
        const std::uint64_t framework_arena = align_up(sink.cursor);
        {
            std::wstring bundle_error;
            const auto data = build_bundle(winand::elf::kBundleCanonicalBase,
                                           framework_arena, framework_order);
            if (!winand::elf::WriteFrameworkBundle(data, framework_output, bundle_error))
                return Fail(error, error_capacity, bundle_error, ERROR_WRITE_FAULT);
        }
        if (!app_lib_count) return ERROR_SUCCESS;

        // App libraries continue the TLS sequence in the disjoint app arena.
        sink.canonical_base = winand::elf::kAppBundleCanonicalBase;
        sink.cursor = 0;
        const size_t framework_count = sink.construction_order.size();
        for (std::uint32_t i = 0; i < app_lib_count; ++i) {
            if (!app_lib_paths[i] || !*app_lib_paths[i])
                return Fail(error, error_capacity, L"Invalid app library path.",
                            ERROR_INVALID_PARAMETER);
            libraries.Load(std::filesystem::path(app_lib_paths[i]));
        }
        const std::vector<std::filesystem::path> app_order(
            sink.construction_order.begin() +
                static_cast<std::ptrdiff_t>(framework_count),
            sink.construction_order.end());
        std::wstring bundle_error;
        const auto data = build_bundle(winand::elf::kAppBundleCanonicalBase,
                                       align_up(sink.cursor), app_order);
        if (!winand::elf::WriteFrameworkBundle(data, app_output, bundle_error))
            return Fail(error, error_capacity, bundle_error, ERROR_WRITE_FAULT);
        return ERROR_SUCCESS;
    } catch (const std::exception& exception) {
        return Fail(error, error_capacity,
            winand::decode_text(exception.what()), ERROR_INVALID_DATA);
    }
}
