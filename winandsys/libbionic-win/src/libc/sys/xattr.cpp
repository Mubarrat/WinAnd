#include <Windows.h>
#include <winternl.h>

#include <array>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "libc/sys/xattr.h"
#include "libc/vfs/mapping.h"
#include "libc/errno.h"

extern "C" NTSTATUS NTAPI NtQueryEaFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, BOOLEAN,
                                      PVOID, ULONG, PULONG, BOOLEAN);
extern "C" NTSTATUS NTAPI NtSetEaFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG);

namespace {

struct File {
    HANDLE handle;
    ~File() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
};

struct Query {
    ULONG next{};
    UCHAR length{};
    char name[256]{};
};
struct Record {
    ULONG next{};
    UCHAR flags{};
    UCHAR length{};
    USHORT size{};
    char data[65536 + 256]{};
};
struct FullEa {
    ULONG next{};
    UCHAR flags{};
    UCHAR length{};
    USHORT size{};
    char name[1]{};
};

std::mutex updates;

int fail(int error) {
    errno = error;
    return -1;
}

int failure(NTSTATUS status) {
    switch (static_cast<ULONG>(status)) {
        case 0xc0000052: // STATUS_NO_EAS_ON_FILE
        case 0xc0000051: // STATUS_NONEXISTENT_EA_ENTRY
        case 0x80000012: // STATUS_NO_MORE_EAS
            return fail(61);
        case 0xc000004f: return fail(95); // STATUS_EAS_NOT_SUPPORTED
        case 0xc0000050: return fail(7); // STATUS_EA_TOO_LARGE
        default: return fail(bionic::vfs::errno_from_windows(RtlNtStatusToDosError(status)));
    }
}

bool encode(const char* name, Query& query, bool writing) {
    if (!name) { fail(14); return false; }
    const std::string_view key(name);
    if (key.empty() || key.size() > 255) { fail(34); return false; }
    if (!key.starts_with("user.") || key.size() == 5) {
        fail(writing ? 95 : 61);
        return false;
    }
    if (key.size() > 124) { fail(95); return false; }
    constexpr std::string_view prefix = "WINAND.";
    constexpr char hex[] = "0123456789ABCDEF";
    std::memcpy(query.name, prefix.data(), prefix.size());
    query.length = static_cast<UCHAR>(prefix.size());
    for (unsigned char byte : key) {
        query.name[query.length++] = hex[byte >> 4];
        query.name[query.length++] = hex[byte & 15];
    }
    return true;
}

int fetch(HANDLE file, Query& query, Record& result) {
    IO_STATUS_BLOCK io{};
    const NTSTATUS status = NtQueryEaFile(file, &io, &result, sizeof(result), TRUE, &query,
        static_cast<ULONG>(offsetof(Query, name) + query.length + 1), nullptr, TRUE);
    if (status != 0) return failure(status);
    if (result.length != query.length || !result.size ||
        std::memcmp(result.data, query.name, query.length) != 0 ||
        result.data[result.length + 1] != 1) return fail(61);
    return 0;
}

int64_t read_attribute(File file, const char* name, void* value, size_t size) {
    if (file.handle == INVALID_HANDLE_VALUE) return -1;
    Query query{};
    if (!encode(name, query, false)) return -1;
    Record result;
    if (fetch(file.handle, query, result) != 0) return -1;
    const size_t needed = result.size - 1;
    if (size == 0) return needed;
    if (size < needed) return fail(34);
    if (!value) return fail(14);
    std::memcpy(value, result.data + result.length + 2, needed);
    return needed;
}

int write_attribute(File file, const char* name, const void* value, size_t size, int flags) {
    if (file.handle == INVALID_HANDLE_VALUE) return -1;
    if (flags != 0 && flags != XATTR_CREATE && flags != XATTR_REPLACE) return fail(22);
    if (size && !value) return fail(14);
    if (size >= UINT16_MAX) return fail(7);
    Query query{};
    if (!encode(name, query, true)) return -1;
    Record result;
    std::lock_guard lock(updates);
    if (flags) {
        const int saved_errno = errno;
        const bool exists = fetch(file.handle, query, result) == 0;
        if (!exists && (errno != 61 || flags == XATTR_REPLACE)) return -1;
        if (exists && flags == XATTR_CREATE) return fail(17);
        errno = saved_errno;
    }
    result.next = 0;
    result.flags = 0;
    result.length = query.length;
    result.size = static_cast<USHORT>(size + 1);
    std::memcpy(result.data, query.name, query.length + 1);
    result.data[result.length + 1] = 1; // NTFS uses an empty value to delete an EA.
    if (size) std::memcpy(result.data + result.length + 2, value, size);
    IO_STATUS_BLOCK io{};
    const auto length = static_cast<ULONG>(offsetof(Record, data) + result.length + 2 + size);
    const NTSTATUS status = NtSetEaFile(file.handle, &io, &result, length);
    return status == 0 ? 0 : failure(status);
}

bool decode_name(const char* encoded, size_t length, std::string& decoded) {
    constexpr std::string_view prefix = "WINAND.";
    if (length <= prefix.size() || std::memcmp(encoded, prefix.data(), prefix.size()) != 0)
        return false;
    const size_t hex_length = length - prefix.size();
    if (hex_length % 2) return false;
    const auto digit = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    };
    decoded.assign("user.");
    decoded.reserve(prefix.size() + hex_length / 2);
    for (size_t i = prefix.size(); i < length; i += 2) {
        const int high = digit(encoded[i]);
        const int low = digit(encoded[i + 1]);
        if (high < 0 || low < 0 || (high == 0 && low == 0)) return false;
        decoded.push_back(static_cast<char>((high << 4) | low));
    }
    return decoded.size() > 5;
}

int64_t list_attributes(File file, char* output, size_t capacity) {
    if (file.handle == INVALID_HANDLE_VALUE) return -1;
    if (capacity && !output) return fail(14);

    std::array<unsigned char, 65536> buffer{};
    IO_STATUS_BLOCK io{};
    const NTSTATUS status = NtQueryEaFile(file.handle, &io, buffer.data(),
        static_cast<ULONG>(buffer.size()), FALSE, nullptr, 0, nullptr, TRUE);
    if (status == 0xc0000052 || status == 0x80000012) return 0;
    if (status != 0) return failure(status);

    try {
        std::vector<std::string> names;
        size_t offset = 0;
        const size_t available = static_cast<size_t>(io.Information);
        while (offset < available) {
            if (available - offset < offsetof(FullEa, name) + 1) return fail(5);
            const auto* entry = reinterpret_cast<const FullEa*>(buffer.data() + offset);
            const size_t record_size = entry->next ? entry->next : available - offset;
            const size_t needed = offsetof(FullEa, name) + entry->length + 1 + entry->size;
            if (record_size < needed || needed > available - offset ||
                entry->name[entry->length] != '\0') return fail(5);
            std::string decoded;
            if (decode_name(entry->name, entry->length, decoded))
                names.push_back(std::move(decoded));
            if (!entry->next) break;
            if (entry->next > available - offset) return fail(5);
            offset += entry->next;
        }

        size_t required = 0;
        for (const auto& name : names) {
            if (name.size() + 1 > SIZE_MAX - required) return fail(34);
            required += name.size() + 1;
        }
        if (!capacity) return static_cast<int64_t>(required);
        if (capacity < required) return fail(34);
        size_t position = 0;
        for (const auto& name : names) {
            std::memcpy(output + position, name.c_str(), name.size() + 1);
            position += name.size() + 1;
        }
        return static_cast<int64_t>(required);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int remove_attribute(File file, const char* name) {
    if (file.handle == INVALID_HANDLE_VALUE) return -1;
    Query query{};
    if (!encode(name, query, true)) return -1;
    Record existing;
    if (fetch(file.handle, query, existing) != 0) return -1;

    Record removal{};
    removal.length = query.length;
    std::memcpy(removal.data, query.name, query.length + 1);
    IO_STATUS_BLOCK io{};
    const auto length = static_cast<ULONG>(offsetof(Record, data) + query.length + 1);
    const NTSTATUS status = NtSetEaFile(file.handle, &io, &removal, length);
    return status == 0 ? 0 : failure(status);
}

constexpr DWORD read_access = FILE_READ_EA;
constexpr DWORD write_access = FILE_READ_EA | FILE_WRITE_EA;

} // namespace

int64_t getxattr(const char* path, const char* name, void* value, size_t size) {
    return read_attribute({bionic::vfs::open_ea_path(path, read_access, false)}, name, value, size);
}
int64_t lgetxattr(const char* path, const char* name, void* value, size_t size) {
    return read_attribute({bionic::vfs::open_ea_path(path, read_access, true)}, name, value, size);
}
int64_t fgetxattr(int fd, const char* name, void* value, size_t size) {
    return read_attribute({bionic::vfs::open_ea_descriptor(fd, read_access)}, name, value, size);
}
int64_t listxattr(const char* path, char* list, size_t size) {
    return list_attributes({bionic::vfs::open_ea_path(path, read_access, false)}, list, size);
}
int64_t llistxattr(const char* path, char* list, size_t size) {
    return list_attributes({bionic::vfs::open_ea_path(path, read_access, true)}, list, size);
}
int64_t flistxattr(int fd, char* list, size_t size) {
    return list_attributes({bionic::vfs::open_ea_descriptor(fd, read_access)}, list, size);
}
int setxattr(const char* path, const char* name, const void* value, size_t size, int flags) {
    return write_attribute({bionic::vfs::open_ea_path(path, write_access, false)}, name, value, size, flags);
}
int lsetxattr(const char* path, const char* name, const void* value, size_t size, int flags) {
    return write_attribute({bionic::vfs::open_ea_path(path, write_access, true)}, name, value, size, flags);
}
int fsetxattr(int fd, const char* name, const void* value, size_t size, int flags) {
    return write_attribute({bionic::vfs::open_ea_descriptor(fd, write_access)}, name, value, size, flags);
}
int removexattr(const char* path, const char* name) {
    return remove_attribute({bionic::vfs::open_ea_path(path, write_access, false)}, name);
}
int lremovexattr(const char* path, const char* name) {
    return remove_attribute({bionic::vfs::open_ea_path(path, write_access, true)}, name);
}
int fremovexattr(int fd, const char* name) {
    return remove_attribute({bionic::vfs::open_ea_descriptor(fd, write_access)}, name);
}
