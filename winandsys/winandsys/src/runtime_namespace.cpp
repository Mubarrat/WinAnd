#include "winand/runtime_namespace.h"

#include <windows.h>
#include <namespaceapi.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

namespace winand::ipc {
namespace {

constexpr uint64_t runtime_info_magic = UINT64_C(0x57494e5254494e46); // WINRTINF
constexpr uint32_t runtime_info_version = 1;
constexpr LONG runtime_info_initializing = 1;
constexpr LONG runtime_info_ready = 2;
constexpr LONG runtime_info_failed = 3;
constexpr DWORD runtime_path_limit = 32760;

struct RuntimeInfoHeader {
    uint64_t magic;
    uint32_t version;
    uint32_t path_characters;
    volatile LONG initialization_state;
    uint32_t reserved;
};

static_assert(sizeof(wchar_t) == 2);

[[noreturn]] void throw_windows_error(const char* operation, DWORD error = GetLastError()) {
    throw std::system_error(static_cast<int>(error), std::system_category(), operation);
}

class KernelHandle {
public:
    explicit KernelHandle(HANDLE value = nullptr) noexcept : value_(value) {}
    ~KernelHandle() { if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_); }
    KernelHandle(const KernelHandle&) = delete;
    KernelHandle& operator=(const KernelHandle&) = delete;
    KernelHandle(KernelHandle&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    KernelHandle& operator=(KernelHandle&& other) noexcept {
        if (this != &other) {
            if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_);
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }
    HANDLE get() const noexcept { return value_; }
    HANDLE release() noexcept { return std::exchange(value_, nullptr); }

private:
    HANDLE value_{};
};

class BoundaryDescriptor {
public:
    explicit BoundaryDescriptor(const wchar_t* name) : handle_(CreateBoundaryDescriptorW(name, 0)) {
        if (!handle_) throw_windows_error("CreateBoundaryDescriptorW");
    }
    ~BoundaryDescriptor() { if (handle_) DeleteBoundaryDescriptor(handle_); }
    BoundaryDescriptor(const BoundaryDescriptor&) = delete;
    BoundaryDescriptor& operator=(const BoundaryDescriptor&) = delete;
    HANDLE* address() noexcept { return &handle_; }
    HANDLE get() const noexcept { return handle_; }

private:
    HANDLE handle_{};
};

class UserSecurity {
public:
    UserSecurity() {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
            throw_windows_error("OpenProcessToken");
        KernelHandle token_handle(token);

        DWORD bytes = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !bytes)
            throw_windows_error("GetTokenInformation(TokenUser)");
        token_user_.resize(bytes);
        if (!GetTokenInformation(token, TokenUser, token_user_.data(), bytes, &bytes))
            throw_windows_error("GetTokenInformation(TokenUser)");
        const auto* user = reinterpret_cast<const TOKEN_USER*>(token_user_.data());

        const auto acl_bytes = sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD) +
            GetLengthSid(user->User.Sid);
        acl_.resize(acl_bytes);
        auto* dacl = reinterpret_cast<PACL>(acl_.data());
        if (!InitializeAcl(dacl, static_cast<DWORD>(acl_.size()), ACL_REVISION) ||
            !AddAccessAllowedAceEx(dacl, ACL_REVISION, 0, GENERIC_ALL, user->User.Sid))
            throw_windows_error("InitializeAcl/AddAccessAllowedAceEx");

        if (!InitializeSecurityDescriptor(&descriptor_, SECURITY_DESCRIPTOR_REVISION) ||
            !SetSecurityDescriptorDacl(&descriptor_, TRUE, dacl, FALSE) ||
            !SetSecurityDescriptorOwner(&descriptor_, user->User.Sid, FALSE))
            throw_windows_error("InitializeSecurityDescriptor");
        attributes_ = {sizeof(SECURITY_ATTRIBUTES), &descriptor_, FALSE};
    }

    SECURITY_ATTRIBUTES* attributes() noexcept { return &attributes_; }

private:
    std::vector<std::byte> token_user_;
    std::vector<std::byte> acl_;
    SECURITY_DESCRIPTOR descriptor_{};
    SECURITY_ATTRIBUTES attributes_{};
};

std::wstring final_directory_path(const std::filesystem::path& directory) {
    KernelHandle handle(CreateFileW(directory.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!handle.get() || handle.get() == INVALID_HANDLE_VALUE)
        throw_windows_error("Open runtime directory");

    const DWORD needed = GetFinalPathNameByHandleW(handle.get(), nullptr, 0,
        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!needed || needed > runtime_path_limit)
        throw_windows_error("GetFinalPathNameByHandleW(size)", needed ? ERROR_FILENAME_EXCED_RANGE : GetLastError());
    std::wstring result(needed, L'\0');
    const DWORD written = GetFinalPathNameByHandleW(handle.get(), result.data(), needed,
        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!written || written >= needed)
        throw_windows_error("GetFinalPathNameByHandleW");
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

std::wstring invariant_lowercase(std::wstring_view source) {
    if (source.empty() || source.size() > INT_MAX)
        throw std::runtime_error("Invalid canonical WinAndSys path length");
    const int source_length = static_cast<int>(source.size());
    const int required = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
        source.data(), source_length, nullptr, 0, nullptr, nullptr, 0);
    if (!required) throw_windows_error("LCMapStringEx(size)");
    std::wstring lowered(static_cast<size_t>(required), L'\0');
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, source.data(), source_length,
        lowered.data(), required, nullptr, nullptr, 0) != required)
        throw_windows_error("LCMapStringEx");
    return lowered;
}

std::array<UCHAR, 32> sha256(std::wstring_view canonical_path) {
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

std::wstring alias_for(std::wstring_view canonical_path) {
    constexpr wchar_t hex[] = L"0123456789abcdef";
    const auto digest = sha256(canonical_path);
    std::wstring alias = L"WinAndSys_";
    alias.reserve(alias.size() + digest.size() * 2);
    for (const auto byte : digest) {
        alias.push_back(hex[byte >> 4]);
        alias.push_back(hex[byte & 0x0f]);
    }
    return alias;
}

bool same_path(std::wstring_view left, std::wstring_view right) noexcept {
    if (left.size() > INT_MAX || right.size() > INT_MAX) return false;
    return CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
        right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

} // namespace

RuntimeIdentity ResolveRuntimeIdentity(const std::filesystem::path& runtime_directory) {
    auto path = invariant_lowercase(final_directory_path(runtime_directory));
    return {path, alias_for(path)};
}

PrivateNamespace::PrivateNamespace(HANDLE handle, std::wstring alias_prefix) noexcept
    : handle_(handle), alias_prefix_(std::move(alias_prefix)) {}

PrivateNamespace::~PrivateNamespace() { Close(); }

PrivateNamespace::PrivateNamespace(PrivateNamespace&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)),
      alias_prefix_(std::move(other.alias_prefix_)) {}

PrivateNamespace& PrivateNamespace::operator=(PrivateNamespace&& other) noexcept {
    if (this != &other) {
        Close();
        handle_ = std::exchange(other.handle_, nullptr);
        alias_prefix_ = std::move(other.alias_prefix_);
    }
    return *this;
}

PrivateNamespace PrivateNamespace::OpenOrCreate(const RuntimeIdentity& identity) {
    if (identity.alias_prefix.size() != 74 || !identity.alias_prefix.starts_with(L"WinAndSys_"))
        throw std::invalid_argument("Invalid WinAndSys namespace alias");

    BoundaryDescriptor boundary(identity.alias_prefix.c_str());
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        throw_windows_error("OpenProcessToken");
    KernelHandle token_handle(token);
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !bytes)
        throw_windows_error("GetTokenInformation(TokenUser)");
    std::vector<std::byte> token_user(bytes);
    if (!GetTokenInformation(token, TokenUser, token_user.data(), bytes, &bytes))
        throw_windows_error("GetTokenInformation(TokenUser)");
    const auto* user = reinterpret_cast<const TOKEN_USER*>(token_user.data());
    if (!AddSIDToBoundaryDescriptor(boundary.address(), user->User.Sid))
        throw_windows_error("AddSIDToBoundaryDescriptor");

    UserSecurity security;
    HANDLE handle = CreatePrivateNamespaceW(security.attributes(), boundary.get(),
        identity.alias_prefix.c_str());
    const DWORD create_error = handle ? ERROR_SUCCESS : GetLastError();
    DWORD open_error = ERROR_SUCCESS;
    if (!handle && (create_error == ERROR_ALREADY_EXISTS || create_error == ERROR_DUP_NAME)) {
        handle = OpenPrivateNamespaceW(boundary.get(), identity.alias_prefix.c_str());
        if (!handle) open_error = GetLastError();
    }
    if (!handle) {
        throw std::runtime_error("CreatePrivateNamespaceW failed with " +
            std::to_string(create_error) + "; OpenPrivateNamespaceW failed with " +
            std::to_string(open_error ? open_error : create_error));
    }
    return PrivateNamespace(handle, identity.alias_prefix);
}

void PrivateNamespace::Close() noexcept {
    if (handle_) ClosePrivateNamespace(handle_, 0);
    handle_ = nullptr;
}

RuntimeInfo::RuntimeInfo(HANDLE section, void* view, std::wstring canonical_path) noexcept
    : section_(section), view_(view), canonical_path_(std::move(canonical_path)) {}

RuntimeInfo::~RuntimeInfo() { Close(); }

RuntimeInfo::RuntimeInfo(RuntimeInfo&& other) noexcept
    : section_(std::exchange(other.section_, nullptr)),
      view_(std::exchange(other.view_, nullptr)),
      canonical_path_(std::move(other.canonical_path_)) {}

RuntimeInfo& RuntimeInfo::operator=(RuntimeInfo&& other) noexcept {
    if (this != &other) {
        Close();
        section_ = std::exchange(other.section_, nullptr);
        view_ = std::exchange(other.view_, nullptr);
        canonical_path_ = std::move(other.canonical_path_);
    }
    return *this;
}

RuntimeInfo RuntimeInfo::OpenOrCreate(const PrivateNamespace& name_space,
                                      const RuntimeIdentity& identity) {
    if (!name_space.native_handle() || name_space.alias_prefix() != identity.alias_prefix ||
        identity.canonical_path.empty() || identity.canonical_path.size() > runtime_path_limit)
        throw std::invalid_argument("RuntimeInfo identity does not match its private namespace");

    const size_t path_bytes = identity.canonical_path.size() * sizeof(wchar_t);
    if (path_bytes > SIZE_MAX - sizeof(RuntimeInfoHeader))
        throw std::runtime_error("Canonical WinAndSys path size overflow");
    const size_t total_bytes = sizeof(RuntimeInfoHeader) + path_bytes;
    const std::wstring object_name = identity.alias_prefix + L"\\RuntimeInfo";
    UserSecurity security;
    const DWORD high = static_cast<DWORD>(static_cast<uint64_t>(total_bytes) >> 32);
    const DWORD low = static_cast<DWORD>(total_bytes);
    SetLastError(ERROR_SUCCESS);
    KernelHandle section(CreateFileMappingW(INVALID_HANDLE_VALUE, security.attributes(),
        PAGE_READWRITE, high, low, object_name.c_str()));
    if (!section.get()) throw_windows_error("Create RuntimeInfo section");
    const bool created = GetLastError() != ERROR_ALREADY_EXISTS;

    void* write_view = nullptr;
    if (created) {
        write_view = MapViewOfFile(section.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0);
        if (!write_view) throw_windows_error("Map new RuntimeInfo section");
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
        write_view = nullptr;
    }

    void* view = MapViewOfFile(section.get(), FILE_MAP_READ, 0, 0, 0);
    if (!view) throw_windows_error("Map RuntimeInfo section read-only");
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQuery(view, &region, sizeof(region))) {
        UnmapViewOfFile(view);
        throw_windows_error("Query RuntimeInfo view");
    }
    const size_t view_bytes = region.RegionSize;
    if (view_bytes < sizeof(RuntimeInfoHeader)) {
        UnmapViewOfFile(view);
        throw std::runtime_error("Truncated RuntimeInfo section");
    }

    auto* header = static_cast<RuntimeInfoHeader*>(view);
    const ULONGLONG deadline = GetTickCount64() + 5000;
    LONG state = 0;
    do {
        MemoryBarrier();
        state = header->initialization_state;
        if (state == runtime_info_ready) break;
        if (state == runtime_info_failed || GetTickCount64() >= deadline) {
            UnmapViewOfFile(view);
            throw std::runtime_error("RuntimeInfo section initialization did not complete");
        }
        Sleep(1);
    } while (true);

    if (header->magic != runtime_info_magic || header->version != runtime_info_version ||
        header->path_characters > runtime_path_limit ||
        header->path_characters > (view_bytes - sizeof(RuntimeInfoHeader)) / sizeof(wchar_t)) {
        UnmapViewOfFile(view);
        throw std::runtime_error("Invalid or truncated RuntimeInfo section header");
    }
    const auto* stored_path = reinterpret_cast<const wchar_t*>(
        static_cast<const std::byte*>(view) + sizeof(RuntimeInfoHeader));
    const std::wstring_view stored(stored_path, header->path_characters);
    if (!same_path(stored, identity.canonical_path)) {
        UnmapViewOfFile(view);
        throw std::runtime_error("WinAndSys namespace hash does not match its canonical path");
    }
    return RuntimeInfo(section.release(), view, identity.canonical_path);
}

void RuntimeInfo::Close() noexcept {
    if (view_) UnmapViewOfFile(view_);
    view_ = nullptr;
    if (section_) CloseHandle(section_);
    section_ = nullptr;
}

} // namespace winand::ipc
