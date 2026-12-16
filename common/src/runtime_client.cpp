#include "winand/runtime_client.h"

#include <windows.h>
#include <bcrypt.h>
#include <namespaceapi.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

namespace winand::runtime_client {
namespace {
namespace fs = std::filesystem;

constexpr uint32_t service_magic = 0x31535657; // WVS1
constexpr size_t max_path_chars = 32767;
constexpr DWORD runtime_path_limit = 32760;
constexpr DWORD broker_wait_ms = 20000;

struct ServiceRecord {
    uint32_t magic;
    uint32_t enabled;
    uint64_t revision;
};

struct CloseHandleDeleter {
    void operator()(HANDLE handle) const noexcept {
        if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
};
using Handle = std::unique_ptr<void, CloseHandleDeleter>;

[[noreturn]] void ThrowWindowsError(const char* operation, DWORD error = GetLastError()) {
    throw std::system_error(static_cast<int>(error), std::system_category(), operation);
}

class KernelHandle {
public:
    explicit KernelHandle(HANDLE value = nullptr) noexcept : value_(value) {}
    ~KernelHandle() { Reset(); }
    KernelHandle(const KernelHandle&) = delete;
    KernelHandle& operator=(const KernelHandle&) = delete;
    KernelHandle(KernelHandle&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    KernelHandle& operator=(KernelHandle&& other) noexcept {
        if (this != &other) {
            Reset();
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }
    HANDLE get() const noexcept { return value_; }
    HANDLE release() noexcept { return std::exchange(value_, nullptr); }
    void Reset() noexcept {
        if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_);
        value_ = nullptr;
    }
private:
    HANDLE value_{};
};

class BoundaryDescriptor {
public:
    explicit BoundaryDescriptor(const wchar_t* name) : handle_(CreateBoundaryDescriptorW(name, 0)) {
        if (!handle_) ThrowWindowsError("CreateBoundaryDescriptorW");
    }
    ~BoundaryDescriptor() { if (handle_) DeleteBoundaryDescriptor(handle_); }
    BoundaryDescriptor(const BoundaryDescriptor&) = delete;
    BoundaryDescriptor& operator=(const BoundaryDescriptor&) = delete;
    HANDLE* address() noexcept { return &handle_; }
    HANDLE get() const noexcept { return handle_; }
private:
    HANDLE handle_{};
};

class PrivateNamespaceHandle {
public:
    explicit PrivateNamespaceHandle(HANDLE value = nullptr) noexcept : value_(value) {}
    ~PrivateNamespaceHandle() { Reset(); }
    PrivateNamespaceHandle(const PrivateNamespaceHandle&) = delete;
    PrivateNamespaceHandle& operator=(const PrivateNamespaceHandle&) = delete;
    PrivateNamespaceHandle(PrivateNamespaceHandle&& other) noexcept
        : value_(std::exchange(other.value_, nullptr)) {}
    PrivateNamespaceHandle& operator=(PrivateNamespaceHandle&& other) noexcept {
        if (this != &other) {
            Reset();
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }
private:
    void Reset() noexcept {
        if (value_) ClosePrivateNamespace(value_, 0);
        value_ = nullptr;
    }
    HANDLE value_{};
};

class UserSecurity {
public:
    UserSecurity() {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
            ThrowWindowsError("OpenProcessToken");
        KernelHandle token_handle(token);

        DWORD bytes = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !bytes)
            ThrowWindowsError("GetTokenInformation(TokenUser)");
        token_user_.resize(bytes);
        if (!GetTokenInformation(token, TokenUser, token_user_.data(), bytes, &bytes))
            ThrowWindowsError("GetTokenInformation(TokenUser)");
        const auto* user = reinterpret_cast<const TOKEN_USER*>(token_user_.data());

        const auto acl_bytes = sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD) +
            GetLengthSid(user->User.Sid);
        acl_.resize(acl_bytes);
        auto* dacl = reinterpret_cast<PACL>(acl_.data());
        if (!InitializeAcl(dacl, static_cast<DWORD>(acl_.size()), ACL_REVISION) ||
            !AddAccessAllowedAceEx(dacl, ACL_REVISION, 0, GENERIC_ALL, user->User.Sid))
            ThrowWindowsError("InitializeAcl/AddAccessAllowedAceEx");

        if (!InitializeSecurityDescriptor(&descriptor_, SECURITY_DESCRIPTOR_REVISION) ||
            !SetSecurityDescriptorDacl(&descriptor_, TRUE, dacl, FALSE) ||
            !SetSecurityDescriptorOwner(&descriptor_, user->User.Sid, FALSE))
            ThrowWindowsError("InitializeSecurityDescriptor");
        attributes_ = {sizeof(SECURITY_ATTRIBUTES), &descriptor_, FALSE};
    }

    SECURITY_ATTRIBUTES* attributes() noexcept { return &attributes_; }

private:
    std::vector<std::byte> token_user_;
    std::vector<std::byte> acl_;
    SECURITY_DESCRIPTOR descriptor_{};
    SECURITY_ATTRIBUTES attributes_{};
};

std::wstring FinalDirectoryPath(const fs::path& directory) {
    KernelHandle handle(CreateFileW(directory.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!handle.get() || handle.get() == INVALID_HANDLE_VALUE)
        ThrowWindowsError("Open runtime directory");

    const DWORD needed = GetFinalPathNameByHandleW(handle.get(), nullptr, 0,
        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!needed || needed > runtime_path_limit)
        ThrowWindowsError("GetFinalPathNameByHandleW(size)", needed ? ERROR_FILENAME_EXCED_RANGE : GetLastError());
    std::wstring result(needed, L'\0');
    const DWORD written = GetFinalPathNameByHandleW(handle.get(), result.data(), needed,
        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!written || written >= needed)
        ThrowWindowsError("GetFinalPathNameByHandleW");
    result.resize(written);

    if (result.starts_with(L"\\\\?\\UNC\\")) {
        result = L"\\\\" + result.substr(8);
    } else if (result.starts_with(L"\\\\?\\")) {
        result.erase(0, 4);
    }
    std::replace(result.begin(), result.end(), L'/', L'\\');
    if (result.empty() || result.size() > runtime_path_limit)
        throw std::runtime_error("Canonical WinAndSys path is empty or too long");
    return result;
}

std::wstring InvariantLowercase(std::wstring_view source) {
    if (source.empty() || source.size() > INT_MAX)
        throw std::runtime_error("Invalid canonical WinAndSys path length");
    const int source_length = static_cast<int>(source.size());
    const int required = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
        source.data(), static_cast<DWORD>(source_length), nullptr, 0, nullptr, nullptr, 0);
    if (!required) ThrowWindowsError("LCMapStringEx(size)");
    std::wstring lowered(static_cast<size_t>(required), L'\0');
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
            source.data(), static_cast<DWORD>(source_length), lowered.data(), required,
            nullptr, nullptr, 0) != required)
        ThrowWindowsError("LCMapStringEx");
    return lowered;
}

std::array<UCHAR, 32> Sha256(std::wstring_view canonical_path) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    NTSTATUS status = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (!BCRYPT_SUCCESS(status)) throw std::runtime_error("Cannot open CNG SHA-256 provider");
    struct AlgorithmGuard {
        BCRYPT_ALG_HANDLE value;
        ~AlgorithmGuard() { if (value) BCryptCloseAlgorithmProvider(value, 0); }
    } algorithm_guard{algorithm};

    ULONG object_bytes = 0;
    ULONG returned = 0;
    status = BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
        reinterpret_cast<PUCHAR>(&object_bytes), sizeof(object_bytes), &returned, 0);
    if (!BCRYPT_SUCCESS(status) || returned != sizeof(object_bytes) || !object_bytes)
        throw std::runtime_error("Cannot query CNG SHA-256 object size");

    std::vector<UCHAR> object(object_bytes);
    BCRYPT_HASH_HANDLE hash = nullptr;
    status = BCryptCreateHash(algorithm, &hash, object.data(), object_bytes, nullptr, 0, 0);
    if (!BCRYPT_SUCCESS(status)) throw std::runtime_error("Cannot create CNG SHA-256 hash");
    struct HashGuard {
        BCRYPT_HASH_HANDLE value;
        ~HashGuard() { if (value) BCryptDestroyHash(value); }
    } hash_guard{hash};

    const size_t byte_count = canonical_path.size() * sizeof(wchar_t);
    if (byte_count > ULONG_MAX) throw std::runtime_error("Canonical path is too long to hash");
    status = BCryptHashData(hash,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(canonical_path.data())),
        static_cast<ULONG>(byte_count), 0);
    if (!BCRYPT_SUCCESS(status)) throw std::runtime_error("Cannot hash canonical WinAndSys path");

    std::array<UCHAR, 32> digest{};
    status = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
    if (!BCRYPT_SUCCESS(status)) throw std::runtime_error("Cannot finalize runtime identity hash");
    return digest;
}

std::wstring AliasFor(std::wstring_view canonical_path) {
    constexpr wchar_t hex[] = L"0123456789abcdef";
    const auto digest = Sha256(canonical_path);
    std::wstring alias = L"WinAndSys_";
    alias.reserve(alias.size() + digest.size() * 2);
    for (const auto byte : digest) {
        alias.push_back(hex[byte >> 4]);
        alias.push_back(hex[byte & 0x0f]);
    }
    return alias;
}

bool SamePath(std::wstring_view left, std::wstring_view right) noexcept {
    if (left.size() > INT_MAX || right.size() > INT_MAX) return false;
    return CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
        right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

constexpr uint64_t runtime_info_magic = UINT64_C(0x57494e5254494e46); // WINRTINF
constexpr uint32_t runtime_info_version = 1;
constexpr LONG runtime_info_initializing = 1;
constexpr LONG runtime_info_ready = 2;
constexpr LONG runtime_info_failed = 3;

struct RuntimeInfoHeader {
    uint64_t magic;
    uint32_t version;
    uint32_t path_characters;
    volatile LONG initialization_state;
    uint32_t reserved;
};

PrivateNamespaceHandle EnsureRuntimeInfo(const Identity& identity) {
    BoundaryDescriptor boundary(identity.alias_prefix.c_str());
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        ThrowWindowsError("OpenProcessToken");
    KernelHandle token_handle(token);
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !bytes)
        ThrowWindowsError("GetTokenInformation(TokenUser)");
    std::vector<std::byte> token_user(bytes);
    if (!GetTokenInformation(token, TokenUser, token_user.data(), bytes, &bytes))
        ThrowWindowsError("GetTokenInformation(TokenUser)");
    const auto* user = reinterpret_cast<const TOKEN_USER*>(token_user.data());
    if (!AddSIDToBoundaryDescriptor(boundary.address(), user->User.Sid))
        ThrowWindowsError("AddSIDToBoundaryDescriptor");

    UserSecurity security;
    HANDLE namespace_handle = CreatePrivateNamespaceW(security.attributes(), boundary.get(),
        identity.alias_prefix.c_str());
    const DWORD create_error = namespace_handle ? ERROR_SUCCESS : GetLastError();
    DWORD open_error = ERROR_SUCCESS;
    if (!namespace_handle && (create_error == ERROR_ALREADY_EXISTS || create_error == ERROR_DUP_NAME)) {
        namespace_handle = OpenPrivateNamespaceW(boundary.get(), identity.alias_prefix.c_str());
        if (!namespace_handle) open_error = GetLastError();
    }
    if (!namespace_handle) {
        throw std::runtime_error("CreatePrivateNamespaceW failed with " +
            std::to_string(create_error) + "; OpenPrivateNamespaceW failed with " +
            std::to_string(open_error ? open_error : create_error));
    }
    PrivateNamespaceHandle namespace_guard{namespace_handle};

    const size_t path_bytes = identity.canonical_path.size() * sizeof(wchar_t);
    if (path_bytes > SIZE_MAX - sizeof(RuntimeInfoHeader))
        throw std::runtime_error("Canonical WinAndSys path size overflow");
    const size_t total_bytes = sizeof(RuntimeInfoHeader) + path_bytes;
    const std::wstring object_name = identity.alias_prefix + L"\\RuntimeInfo";
    const DWORD high = static_cast<DWORD>(static_cast<uint64_t>(total_bytes) >> 32);
    const DWORD low = static_cast<DWORD>(total_bytes);
    SetLastError(ERROR_SUCCESS);
    KernelHandle section(CreateFileMappingW(INVALID_HANDLE_VALUE, security.attributes(),
        PAGE_READWRITE, high, low, object_name.c_str()));
    if (!section.get()) ThrowWindowsError("Create RuntimeInfo section");
    const bool created = GetLastError() != ERROR_ALREADY_EXISTS;

    if (created) {
        void* write_view = MapViewOfFile(section.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0);
        if (!write_view) ThrowWindowsError("Map new RuntimeInfo section");
        struct ViewGuard {
            void* value;
            ~ViewGuard() { if (value) UnmapViewOfFile(value); }
        } view_guard{write_view};
        std::memset(write_view, 0, total_bytes);
        auto* header = static_cast<RuntimeInfoHeader*>(write_view);
        InterlockedExchange(&header->initialization_state, runtime_info_initializing);
        header->version = runtime_info_version;
        header->path_characters = static_cast<uint32_t>(identity.canonical_path.size());
        std::memcpy(static_cast<std::byte*>(write_view) + sizeof(RuntimeInfoHeader),
            identity.canonical_path.data(), path_bytes);
        header->magic = runtime_info_magic;
        MemoryBarrier();
        InterlockedExchange(&header->initialization_state, runtime_info_ready);
    }

    void* view = MapViewOfFile(section.get(), FILE_MAP_READ, 0, 0, 0);
    if (!view) ThrowWindowsError("Map RuntimeInfo section read-only");
    struct ViewGuard {
        void* value;
        ~ViewGuard() { if (value) UnmapViewOfFile(value); }
    } view_guard2{view};
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQuery(view, &region, sizeof(region)))
        ThrowWindowsError("Query RuntimeInfo view");
    const size_t view_bytes = region.RegionSize;
    if (view_bytes < sizeof(RuntimeInfoHeader))
        throw std::runtime_error("Truncated RuntimeInfo section");

    auto* header = static_cast<RuntimeInfoHeader*>(view);
    const ULONGLONG deadline = GetTickCount64() + 5000;
    LONG state = 0;
    do {
        MemoryBarrier();
        state = header->initialization_state;
        if (state == runtime_info_ready) break;
        if (state == runtime_info_failed || GetTickCount64() >= deadline)
            throw std::runtime_error("RuntimeInfo section initialization did not complete");
        Sleep(1);
    } while (true);

    if (header->magic != runtime_info_magic || header->version != runtime_info_version ||
        header->path_characters > runtime_path_limit ||
        header->path_characters > (view_bytes - sizeof(RuntimeInfoHeader)) / sizeof(wchar_t))
        throw std::runtime_error("Invalid or truncated RuntimeInfo section header");
    const auto* stored_path = reinterpret_cast<const wchar_t*>(
        static_cast<const std::byte*>(view) + sizeof(RuntimeInfoHeader));
    const std::wstring_view stored(stored_path, header->path_characters);
    if (!SamePath(stored, identity.canonical_path))
        throw std::runtime_error("WinAndSys namespace hash does not match its canonical path");
    return namespace_guard;
}

fs::path ServiceConfig(const fs::path& root, const std::wstring& name) {
    return root / L"services" / (NormalizeServiceName(name) + L".bin");
}

std::wstring StopEvent(const std::wstring& alias, const std::wstring& name) {
    return L"Local\\" + alias + L".Service." + NormalizeServiceName(name);
}

Service ReadService(const fs::path& file) {
    const auto size = fs::file_size(file);
    if (size <= sizeof(ServiceRecord) || size > sizeof(ServiceRecord) + max_path_chars * sizeof(wchar_t) ||
        (size - sizeof(ServiceRecord)) % sizeof(wchar_t))
        throw std::runtime_error("Invalid runtime service file size");
    std::ifstream stream(file, std::ios::binary);
    ServiceRecord header{};
    std::wstring path((size - sizeof(header)) / sizeof(wchar_t), L'\0');
    if (!stream.read(reinterpret_cast<char*>(&header), sizeof(header)) ||
        !stream.read(reinterpret_cast<char*>(path.data()), path.size() * sizeof(wchar_t)) ||
        header.magic != service_magic || header.enabled > 1 ||
        path.find_first_of(std::wstring_view(L"\0\"\r\n", 4)) != path.npos ||
        !fs::path(path).is_absolute())
        throw std::runtime_error("Invalid runtime service record");
    return {NormalizeServiceName(file.stem().wstring()), fs::path(path),
            header.enabled != 0, header.revision};
}

std::wstring Quote(std::wstring_view value) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (const wchar_t ch : value) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        if (ch == L'"') result.append(slashes * 2 + 1, L'\\');
        else result.append(slashes, L'\\');
        slashes = 0;
        result.push_back(ch);
    }
    result.append(slashes * 2, L'\\');
    result.push_back(L'"');
    return result;
}

constexpr uint64_t broker_magic = UINT64_C(0x57494e42524f4b52); // WINBROKR
constexpr uint32_t broker_version = 4;
constexpr LONG broker_starting = 1;
constexpr LONG broker_ready = 2;
constexpr LONG broker_failed = 3;
constexpr LONG broker_stopping = 4;
constexpr size_t broker_slot_count = 32;

struct BrokerSlot {
    volatile LONG claimed;
    volatile LONG owner_pid;
    volatile LONG generation;
    volatile LONG request_pending;
    volatile LONG reply_ready;
};

struct BrokerControl {
    uint64_t magic;
    uint32_t version;
    volatile LONG state;
    volatile LONG process_id;
    volatile LONG launcher_lock;
    BrokerSlot slots[broker_slot_count];
};

} // namespace

Identity ResolveIdentity(const fs::path& runtime_directory) {
    auto path = InvariantLowercase(FinalDirectoryPath(runtime_directory));
    return {path, AliasFor(path)};
}

std::wstring NormalizeServiceName(std::wstring name) {
    if (name.empty() || name.size() > 80 ||
        name.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != name.npos ||
        name.back() == L'.')
        throw std::runtime_error("Expected a service name with 1–80 ASCII letters, digits, dots, underscores or hyphens");
    for (wchar_t& ch : name)
        if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
    const auto stem = name.substr(0, name.find(L'.'));
    if (stem == L"con" || stem == L"prn" || stem == L"aux" || stem == L"nul" ||
        (stem.size() == 4 && (stem.starts_with(L"com") || stem.starts_with(L"lpt")) &&
         stem.back() >= L'0' && stem.back() <= L'9'))
        throw std::runtime_error("Reserved Windows service filename");
    return name;
}

std::vector<Service> ReadServices(const fs::path& root) {
    const fs::path dir = root / L"services";
    std::vector<Service> entries;
    if (!fs::exists(dir)) return entries;
    for (const auto& file : fs::directory_iterator(dir)) {
        if (!file.is_regular_file() || file.path().extension() != L".bin") continue;
        try {
            entries.push_back(ReadService(file.path()));
        } catch (const std::exception& error) {
            std::cerr << "WinAnd service configuration: " << error.what() << '\n';
        }
    }
    return entries;
}

void WriteService(const fs::path& root, const Service& entry, bool replace) {
    const auto path = entry.executable.wstring();
    if (path.empty() || path.size() > max_path_chars || !entry.executable.is_absolute() ||
        path.find_first_of(std::wstring_view(L"\0\"\r\n", 4)) != path.npos)
        throw std::runtime_error("Invalid service executable path");
    const auto destination = ServiceConfig(root, entry.name);
    fs::create_directories(destination.parent_path());
    auto temp = destination;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(GetCurrentThreadId()) + L".tmp";
    try {
        std::ofstream stream(temp, std::ios::binary | std::ios::trunc);
        const ServiceRecord header{service_magic, entry.enabled ? 1u : 0u, entry.revision};
        stream.write(reinterpret_cast<const char*>(&header), sizeof(header));
        stream.write(reinterpret_cast<const char*>(path.data()), path.size() * sizeof(wchar_t));
        stream.close();
        if (!stream || !MoveFileExW(temp.c_str(), destination.c_str(),
                MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0)))
            throw std::runtime_error("Cannot publish runtime service configuration");
    } catch (...) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        throw;
    }
}

void RemoveService(const fs::path& root, const std::wstring& name) {
    if (!fs::remove(ServiceConfig(root, name))) throw std::runtime_error("Service is not registered");
}

bool ServiceRunning(const std::wstring& runtime_alias, const std::wstring& name) {
    const Handle event(OpenEventW(SYNCHRONIZE, FALSE, StopEvent(runtime_alias, name).c_str()));
    return static_cast<bool>(event);
}

uint32_t EnsureBroker(const fs::path& runtime_directory, const fs::path& broker_executable) {
    const auto identity = ResolveIdentity(runtime_directory);
    auto namespace_handle = EnsureRuntimeInfo(identity);

    const std::wstring base = identity.alias_prefix + L"\\";
    const std::wstring section_name = base + L"BrokerControl";
    const std::wstring event_name = base + L"BrokerReady";
    SetLastError(ERROR_SUCCESS);
    KernelHandle section(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        0, 4096, section_name.c_str()));
    if (!section.get()) ThrowWindowsError("Create broker control section");
    const bool created = GetLastError() != ERROR_ALREADY_EXISTS;
    void* view_ptr = MapViewOfFile(section.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 4096);
    if (!view_ptr) ThrowWindowsError("Map broker control section");
    struct ViewGuard {
        void* value;
        ~ViewGuard() { if (value) UnmapViewOfFile(value); }
    } view_guard{view_ptr};
    auto* control = static_cast<BrokerControl*>(view_ptr);

    KernelHandle ready_event(CreateEventW(nullptr, TRUE, FALSE, event_name.c_str()));
    if (!ready_event.get()) ThrowWindowsError("Create broker readiness event");

    auto broker_alive = [](DWORD pid) {
        if (!pid) return false;
        Handle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
        return process.get() && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT;
    };

    auto start_broker = [&]() -> DWORD {
        ResetEvent(ready_event.get());
        InterlockedExchange(&control->state, broker_starting);
        control->version = broker_version;
        control->magic = broker_magic;
        MemoryBarrier();
        std::wstring command = Quote(broker_executable.wstring()) + L" --runtime-dir " +
            Quote(runtime_directory.wstring());
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process_info{};
        if (!CreateProcessW(broker_executable.c_str(), command.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, nullptr, runtime_directory.c_str(),
            &startup, &process_info)) {
            const DWORD error = GetLastError();
            InterlockedExchange(&control->state, broker_failed);
            SetEvent(ready_event.get());
            ThrowWindowsError("Start winandsys.exe", error);
        }
        CloseHandle(process_info.hThread);
        Handle process(process_info.hProcess);
        InterlockedExchange(&control->process_id, static_cast<LONG>(process_info.dwProcessId));
        const HANDLE wait_handles[] = {ready_event.get(), process.get()};
        const DWORD wait = WaitForMultipleObjects(2, wait_handles, FALSE, broker_wait_ms);
        if (wait == WAIT_OBJECT_0 + 1) {
            DWORD exit_code = STILL_ACTIVE;
            if (!GetExitCodeProcess(process.get(), &exit_code))
                exit_code = GetLastError();
            InterlockedExchange(&control->state, broker_failed);
            SetEvent(ready_event.get());
            throw std::runtime_error("winandsys.exe exited before publishing readiness (exit code " +
                std::to_string(exit_code) + ")");
        }
        if (wait == WAIT_TIMEOUT) {
            TerminateProcess(process.get(), ERROR_TIMEOUT);
            InterlockedExchange(&control->state, broker_failed);
            SetEvent(ready_event.get());
            throw std::runtime_error("winandsys.exe did not become ready before timeout");
        }
        if (wait == WAIT_FAILED) ThrowWindowsError("Wait for winandsys.exe readiness");
        MemoryBarrier();
        if (control->magic != broker_magic || control->version != broker_version ||
            control->state != broker_ready || static_cast<DWORD>(control->process_id) != process_info.dwProcessId ||
            WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
            throw std::runtime_error("winandsys.exe published an invalid readiness record");
        return process_info.dwProcessId;
    };

    const ULONGLONG deadline = GetTickCount64() + broker_wait_ms;
    for (;;) {
        MemoryBarrier();
        if (control->magic == broker_magic && control->version == broker_version &&
            control->state == broker_ready && control->process_id > 0) {
            const DWORD pid = static_cast<DWORD>(control->process_id);
            if (broker_alive(pid)) return pid;
        }
        const LONG state = control->state;
        const DWORD pid = control->process_id > 0 ? static_cast<DWORD>(control->process_id) : 0;
        if (!broker_alive(pid) && (created || state == broker_failed || state == broker_stopping ||
                state == broker_ready || state == 0)) {
            if (InterlockedCompareExchange(&control->launcher_lock, 1, 0) == 0) {
                struct LauncherGuard {
                    BrokerControl& control;
                    ~LauncherGuard() { InterlockedExchange(&control.launcher_lock, 0); }
                } launcher_guard{*control};
                MemoryBarrier();
                const LONG locked_state = control->state;
                const DWORD locked_pid = control->process_id > 0
                    ? static_cast<DWORD>(control->process_id) : 0;
                if (!broker_alive(locked_pid) && (created || locked_state == broker_failed ||
                        locked_state == broker_stopping || locked_state == broker_ready || locked_state == 0))
                    return start_broker();
            }
        }
        if (GetTickCount64() >= deadline)
            throw std::runtime_error("Timed out waiting for winandsys.exe readiness");
        Sleep(1);
    }
}

} // namespace winand::runtime_client
