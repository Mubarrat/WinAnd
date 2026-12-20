#include <Windows.h>
#include <winioctl.h>
#include <winternl.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <span>
#include <string>
#include <vector>

#include "libc/fcntl.h"
#include "libc/android/fdsan.h"
#include "libc/dirent.h"
#include "libc/linux/ashmem.h"
#include "libc/malloc.h"
#include "libc/stdlib.h"
#include "libc/poll.h"
#include "libc/stdio.h"
#include "libc/sys/eventfd.h"
#include "libc/sys/timerfd.h"
#include "libc/sys/inotify.h"
#include "libc/sys/mount.h"
#include <chrono>
#include <deque>
#include "libc/sys/epoll.h"
#include "libc/sys/file.h"
#include "libc/sys/mman.h"
#include "libc/sys/pidfd.h"
#include "libc/sys/wait.h"
#include "libc/sys/random.h"
#include "libc/sys/sendfile.h"
#include "libc/sys/socket.h"
#include "libc/sys/stat.h"
#include "libc/sys/time.h"
#include "libc/unistd.h"
#include "libc/termios.h"
#include "libc/vfs/path.h"
#include "libc/vfs/mapping.h"
#include "libc/vfs/devtools_snapshot.h"
#include "libc/vfs/proc.h"
#include "libc/vfs/socket.h"
#include "libc/vfs/volume.h"
#include "winand/runtime_namespace.h"
#include "winand/binder_transport.h"
#include "winand/binder/commands.hpp"
#include "winand/binder/activity_launch.hpp"
#include "export.h"

struct DIR {
    std::mutex mutex;
    int fd = -1;
    HANDLE scan = INVALID_HANDLE_VALUE;
    bool restart = true;
    bool eof = false;
    size_t next = 0;
    int64_t index = 0;
    int virtual_directory = 0;
    DWORD drives = 0;
    alignas(FILE_ID_BOTH_DIR_INFO) std::array<unsigned char, 64 * 1024> buffer;
    struct dirent entry{};
    struct dirent64 entry64{};

    ~DIR() {
        if (scan != INVALID_HANDLE_VALUE) CloseHandle(scan);
    }
};

namespace {

thread_local int guest_errno;
std::mutex pending_activity_mutex;
std::u16string pending_activity_package;
std::u16string pending_activity_class;

bool capture_activity_launch(std::span<const std::byte> parcel) {
    using namespace winand::ipc::binder;
    constexpr size_t fixed_offset = 2 * sizeof(uint32_t);
    if (parcel.size() < fixed_offset + sizeof(ActivityLaunchReplyHeader)) return false;
    ActivityLaunchReplyHeader header{};
    std::memcpy(&header, parcel.data() + fixed_offset, sizeof(header));
    if (header.magic != activity_launch_reply_magic ||
        header.version != activity_launch_reply_version ||
        header.package_units == 0 || header.package_units > 1024 ||
        header.class_units == 0 || header.class_units > 4096) return false;

    size_t cursor = fixed_offset + sizeof(header);
    auto read_string16 = [&](uint32_t expected, std::u16string& value) {
        if (cursor > parcel.size() || parcel.size() - cursor < sizeof(uint32_t)) return false;
        uint32_t length{};
        std::memcpy(&length, parcel.data() + cursor, sizeof(length));
        cursor += sizeof(length);
        if (length != expected || length > (parcel.size() - cursor) / sizeof(char16_t))
            return false;
        const auto* text = reinterpret_cast<const char16_t*>(parcel.data() + cursor);
        value.assign(text, text + length);
        cursor += static_cast<size_t>(length) * sizeof(char16_t);
        if (parcel.size() - cursor < sizeof(uint32_t)) return false;
        char16_t terminator{};
        std::memcpy(&terminator, parcel.data() + cursor, sizeof(terminator));
        if (terminator != 0) return false;
        cursor += sizeof(terminator);
        cursor = (cursor + 3) & ~size_t{3};
        return cursor <= parcel.size();
    };

    std::u16string package;
    std::u16string class_name;
    if (!read_string16(header.package_units, package) ||
        !read_string16(header.class_units, class_name)) return false;
    {
        std::lock_guard lock(pending_activity_mutex);
        pending_activity_package = std::move(package);
        pending_activity_class = std::move(class_name);
    }
    return true;
}

int fail(int error) {
    guest_errno = error;
    return -1;
}

bool is_ashmem_device(std::string_view path) noexcept {
    constexpr std::string_view prefix = "/dev/ashmem";
    if (path == prefix) return true;
    if (!path.starts_with(prefix)) return false;
    const auto boot_id = path.substr(prefix.size());
    if (boot_id.size() != 36) return false;
    for (size_t index = 0; index < boot_id.size(); ++index) {
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (boot_id[index] != '-') return false;
            continue;
        }
        const char value = boot_id[index];
        if (!((value >= '0' && value <= '9') ||
              (value >= 'a' && value <= 'f') ||
              (value >= 'A' && value <= 'F'))) return false;
    }
    return true;
}

using BinderWriteRead64 = winand::ipc::binder::kernel::BinderWriteRead64;

int windows_error(DWORD error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE: return 2;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION: return 13;
    case ERROR_INVALID_HANDLE: return 9;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY: return 12;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS: return 17;
    case ERROR_NOT_SAME_DEVICE: return 18;
    case ERROR_DIRECTORY: return 20;
    case ERROR_INVALID_NAME:
    case ERROR_INVALID_PARAMETER:
    case ERROR_NEGATIVE_SEEK: return 22;
    case ERROR_TOO_MANY_OPEN_FILES: return 24;
    case ERROR_DISK_FULL: return 28;
    case ERROR_BROKEN_PIPE:
    case ERROR_NO_DATA: return 32;
    case ERROR_FILENAME_EXCED_RANGE: return 36;
    case ERROR_DIR_NOT_EMPTY: return 39;
    default: return 5;
    }
}

enum class NodeKind {
    handle, null_device, random, snapshot, virtual_directory, ashmem, binder, pipe, event, timer,
    inotify, socket, epoll, process
};

uint32_t poll_revision = 0;

void notify_poll() {
    std::atomic_ref(poll_revision).fetch_add(1, std::memory_order_release);
    WakeByAddressAll(&poll_revision);
}

enum VirtualDirectory {
    no_directory, proc_root, proc_process, dev_root, guest_root, drives_root,
    storage_root, emulated_root, data_root, user_root, local_root
};

VirtualDirectory virtual_directory(std::string_view path) {
    if (path == "/") return guest_root;
    if (path == "/mnt") return drives_root;
    if (path == "/storage") return storage_root;
    if (path == "/storage/emulated") return emulated_root;
    if (path == "/data") return data_root;
    if (path == "/data/user") return user_root;
    if (path == "/data/local") return local_root;
    if (path == "/dev") return dev_root;
    if (path == "/proc") return proc_root;
    if (path == "/proc/self" ||
        (path.starts_with("/proc/") && path.substr(6) == std::to_string(GetCurrentProcessId()))) {
        return proc_process;
    }
    return no_directory;
}

// Duplicates share this object, including the Win32 file pointer and access flags.
std::atomic<uint64_t> next_ashmem_shared_object_id{1};
std::atomic<uint64_t> next_shared_mapping_object_id{1};
struct Ashmem {
    uint64_t size = 0;
    int protection = PROT_READ | PROT_WRITE | PROT_EXEC;
    std::array<char, ASHMEM_NAME_LEN> name = {"dev/ashmem"};
    uint64_t shared_object_id = 0;
};

struct Pipe {
    static constexpr size_t capacity = 65536;
    static constexpr size_t atomic_write = 4096;
    std::array<unsigned char, capacity> buffer;
    std::mutex mutex;
    std::condition_variable changed;
    size_t head = 0;
    size_t size = 0;
    bool reader = true;
    bool writer = true;
    uint64_t inode = 0;
};

struct EventCounter {
    std::mutex mutex;
    std::condition_variable changed;
    eventfd_t count = 0;
    bool semaphore = false;
};

struct Timer {
    std::mutex mutex;
    std::condition_variable changed;
    int clock = CLOCK_MONOTONIC;
    int deadline_clock = CLOCK_MONOTONIC;
    int64_t deadline = 0;
    int64_t interval = 0;
};

struct DirectoryWatch {
    HANDLE directory = INVALID_HANDLE_VALUE;
    OVERLAPPED io{};
    alignas(DWORD) std::array<unsigned char, 16384> buffer{};
    std::wstring path;
    uint32_t mask = 0, rename_cookie = 0;
    bool pending = false;

    ~DirectoryWatch() {
        if (pending) {
            CancelIoEx(directory, &io);
            DWORD ignored;
            GetOverlappedResult(directory, &io, &ignored, TRUE);
        }
        if (directory != INVALID_HANDLE_VALUE) CloseHandle(directory);
        if (io.hEvent) CloseHandle(io.hEvent);
    }

    bool start() {
        const HANDLE event = io.hEvent;
        io = {};
        io.hEvent = event;
        ResetEvent(event);
        pending = ReadDirectoryChangesW(directory, buffer.data(), static_cast<DWORD>(buffer.size()),
            FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_ATTRIBUTES |
                FILE_NOTIFY_CHANGE_SECURITY | FILE_NOTIFY_CHANGE_SIZE,
            nullptr, &io, nullptr) != FALSE;
        return pending;
    }
};

struct Inotify {
    std::mutex mutex;
    std::condition_variable changed;
    std::map<int, std::unique_ptr<DirectoryWatch>> watches;
    std::deque<std::vector<char>> events;
    uint32_t next_cookie = 0;
    int next_watch = 1;
};

struct FileDescription;

struct EpollRegistration {
    int fd;
    std::weak_ptr<FileDescription> file;
    epoll_event event;
    bool enabled = true;
};

struct Epoll {
    std::mutex mutex;
    std::vector<EpollRegistration> registered;
    size_t cursor = 0;
};

struct ProcessLockFile;

struct FileDescription {
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::shared_ptr<ProcessLockFile> process_lock;
    NodeKind kind = NodeKind::handle;
    std::atomic<int> flags{O_RDONLY};
    bool directory = false;
    bool memfd = false;
    std::string guest_path;
    std::string snapshot;
    int64_t position = 0;
    std::mutex io;
    std::mutex flock_mutex;
    int flock_kind = 0;
    std::unique_ptr<Ashmem> ashmem;
    uint64_t shared_mapping_object_id = 0;
    std::shared_ptr<Pipe> pipe;
    std::unique_ptr<EventCounter> event;
    std::unique_ptr<Timer> timer;
    std::unique_ptr<Inotify> inotify;
    std::shared_ptr<bionic::vfs::Socket> socket;
    std::shared_ptr<winand::ipc::BrokerLease> broker_lease;
    std::mutex binder_buffer_mutex;
    std::map<uintptr_t, void*> binder_buffers;
    std::unique_ptr<Epoll> epoll;

    ~FileDescription() {
        for (const auto& [address, allocation] : binder_buffers) {
            static_cast<void>(address);
            HeapFree(GetProcessHeap(), 0, allocation);
        }
        if (pipe) {
            {
                std::lock_guard lock(pipe->mutex);
                if ((flags & O_ACCMODE) == O_RDONLY) pipe->reader = false;
                else pipe->writer = false;
            }
            pipe->changed.notify_all();
            notify_poll();
        }
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
};

struct ProcessLockFile {
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::mutex mutex;
    std::map<std::pair<uint64_t, uint64_t>, unsigned char> ranges;

    ~ProcessLockFile() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
};

struct FileIdentity {
    DWORD volume = 0;
    DWORD index_high = 0;
    DWORD index_low = 0;

    bool operator<(const FileIdentity& other) const noexcept {
        if (volume != other.volume) return volume < other.volume;
        if (index_high != other.index_high) return index_high < other.index_high;
        return index_low < other.index_low;
    }
};

std::shared_ptr<ProcessLockFile> get_process_lock_file(FileDescription& file) {
    if (file.process_lock) return file.process_lock;

    BY_HANDLE_FILE_INFORMATION information{};
    if (!GetFileInformationByHandle(file.handle, &information)) return {};
    const FileIdentity identity{information.dwVolumeSerialNumber,
                                information.nFileIndexHigh,
                                information.nFileIndexLow};

    static std::mutex registry_mutex;
    static std::map<FileIdentity, std::weak_ptr<ProcessLockFile>> registry;
    std::lock_guard lock(registry_mutex);
    if (const auto entry = registry.find(identity); entry != registry.end()) {
        if (auto shared = entry->second.lock()) {
            file.process_lock = std::move(shared);
            return file.process_lock;
        }
    }

    auto shared = std::make_shared<ProcessLockFile>();
    if (!DuplicateHandle(GetCurrentProcess(), file.handle, GetCurrentProcess(),
                         &shared->handle, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        return {};
    }
    registry[identity] = shared;
    file.process_lock = shared;
    return shared;
}

void release_binder_buffers(const std::shared_ptr<FileDescription>& file,
                            std::span<const std::byte> commands) {
    size_t cursor = 0;
    while (commands.size() - cursor >= sizeof(uint32_t)) {
        uint32_t command{};
        std::memcpy(&command, commands.data() + cursor, sizeof(command));
        cursor += sizeof(command);
        if (command == winand::ipc::binder::kernel::bc_free_buffer) {
            if (commands.size() - cursor < sizeof(uint64_t)) return;
            uintptr_t address{};
            std::memcpy(&address, commands.data() + cursor, sizeof(address));
            {
                std::lock_guard lock(file->binder_buffer_mutex);
                const auto entry = file->binder_buffers.find(address);
                if (entry != file->binder_buffers.end()) {
                    HeapFree(GetProcessHeap(), 0, entry->second);
                    file->binder_buffers.erase(entry);
                }
            }
            cursor += winand::ipc::binder::kernel::PayloadSize(command);
            continue;
        }
        if (!winand::ipc::binder::kernel::IsWriteCommand(command)) return;
        const size_t payload = winand::ipc::binder::kernel::PayloadSize(command);
        if (payload > commands.size() - cursor) return;
        cursor += payload;
    }
}

class Descriptors {
    struct Entry {
        std::shared_ptr<FileDescription> file;
        int flags = 0;
        uint64_t owner_tag = 0;
    };

public:
    uint64_t owner_tag(int fd) {
        std::lock_guard lock(mutex_);
        const auto entry = files_.find(fd);
        return entry != files_.end() && entry->second.file ? entry->second.owner_tag : 0;
    }

    bool exchange_owner_tag(int fd, uint64_t expected, uint64_t replacement) {
        std::lock_guard lock(mutex_);
        const auto entry = files_.find(fd);
        if (entry == files_.end() || !entry->second.file) return true;
        if (entry->second.owner_tag != expected) return false;
        entry->second.owner_tag = replacement;
        return true;
    }

    Descriptors() {
        const DWORD standard[] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
        for (int fd = 0; fd < 3; ++fd) {
            auto& entry = files_[fd];
            const HANDLE original = GetStdHandle(standard[fd]);
            if (original == nullptr || original == INVALID_HANDLE_VALUE) continue;
            auto file = std::make_shared<FileDescription>();
            if (!DuplicateHandle(GetCurrentProcess(), original, GetCurrentProcess(), &file->handle,
                                 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                file->handle = INVALID_HANDLE_VALUE;
                continue;
            }
            file->flags = fd == 0 ? O_RDONLY : O_WRONLY;
            entry.file = std::move(file);
        }
    }

    std::shared_ptr<FileDescription> get(int fd) {
        std::lock_guard lock(mutex_);
        const auto entry = files_.find(fd);
        return entry == files_.end() ? nullptr : entry->second.file;
    }

    int insert(std::shared_ptr<FileDescription> file) {
        const int flags = file->flags & O_CLOEXEC ? FD_CLOEXEC : 0;
        std::lock_guard lock(mutex_);
        return insert_locked(std::move(file), 0, flags);
    }

    int insert_pair(const std::shared_ptr<FileDescription>& reader,
                    const std::shared_ptr<FileDescription>& writer, int* fds) {
        const int flags = reader->flags & O_CLOEXEC ? FD_CLOEXEC : 0;
        std::lock_guard lock(mutex_);
        const int first = insert_locked(reader, 0, flags);
        if (first < 0) return -1;
        try {
            const int second = insert_locked(writer, 0, flags);
            if (second >= 0) {
                fds[0] = first;
                fds[1] = second;
                return 0;
            }
        } catch (...) {
            files_.erase(first);
            throw;
        }
        files_.erase(first);
        return -1;
    }

    int duplicate_at_least(int fd, int minimum, int flags) {
        std::lock_guard lock(mutex_);
        const auto entry = files_.find(fd);
        if (entry == files_.end() || !entry->second.file) return fail(9);
        if (minimum < 0) return fail(22);
        return insert_locked(entry->second.file, minimum, flags);
    }

    int duplicate_to(int fd, int destination, int flags) {
        std::shared_ptr<FileDescription> replaced;
        std::lock_guard lock(mutex_);
        const auto entry = files_.find(fd);
        if (entry == files_.end() || !entry->second.file) return fail(9);
        if (fd != destination) {
            auto& target = files_[destination];
            replaced = std::move(target.file);
            target = {entry->second.file, flags};
        }
        return destination;
    }

    int descriptor_flags(int fd, bool set, int flags = 0) {
        std::lock_guard lock(mutex_);
        const auto entry = files_.find(fd);
        if (entry == files_.end() || !entry->second.file) return fail(9);
        if (!set) return entry->second.flags;
        entry->second.flags = flags & FD_CLOEXEC;
        return 0;
    }

    int remove(int fd, std::optional<uint64_t> tag = {}) {
        std::map<int, Entry>::node_type removed;
        {
            std::lock_guard lock(mutex_);
            const auto entry = files_.find(fd);
            if (entry == files_.end() || !entry->second.file) return fail(9);
            if (tag && *tag != entry->second.owner_tag) {
                std::fputs("fdsan: closing a guest descriptor with the wrong owner tag\n", stderr);
                bionic_abort();
            }
            removed = files_.extract(entry);
        }
        return 0;
    }

private:
    int insert_locked(std::shared_ptr<FileDescription> file, int minimum, int flags) {
        int fd = minimum;
        for (auto entry = files_.lower_bound(fd); entry != files_.end(); ++entry) {
            if (entry->first != fd) break;
            if (fd == (std::numeric_limits<int>::max)()) return fail(24);
            ++fd;
        }
        files_.emplace(fd, Entry{std::move(file), flags});
        return fd;
    }

    std::mutex mutex_;
    std::map<int, Entry> files_;
};

Descriptors& descriptors() {
    static Descriptors table;
    return table;
}

const bionic::vfs::Mounts& mounts() {
    static const auto configured = [] {
        auto result = bionic::vfs::load_mounts();
        bionic::vfs::publish_mount_snapshot(result, {});
        return result;
    }();
    return configured;
}

std::mutex cwd_mutex;
std::string guest_cwd = "/";
std::mutex bind_mount_mutex;
std::map<std::string, std::wstring, std::less<>> bind_mounts;

std::optional<bionic::vfs::RoutedPath> resolve_path(int dirfd, const char* path) {
    std::string_view directory = "/";
    std::string current;
    std::shared_ptr<FileDescription> parent;
    if (*path != '/') {
        if (dirfd == AT_FDCWD) {
            std::lock_guard lock(cwd_mutex);
            current = guest_cwd;
            directory = current;
        } else {
            parent = descriptors().get(dirfd);
            if (!parent || !parent->directory) {
                fail(parent ? 20 : 9);
                return std::nullopt;
            }
            directory = parent->guest_path;
        }
    }
    auto routed = bionic::vfs::route_path(mounts(), directory, path);
    if (!routed) fail(2);
    if (routed && routed->kind == bionic::vfs::PathKind::disk) {
        std::lock_guard lock(bind_mount_mutex);
        std::string_view prefix = routed->guest;
        while (prefix.size() > 1) {
            const auto mount = bind_mounts.find(prefix);
            if (mount != bind_mounts.end()) {
                auto temporary_routes = mounts();
                temporary_routes.temp = mount->second;
                const auto redirected = bionic::vfs::route_path(temporary_routes, "/",
                    "/data/local/tmp" + routed->guest.substr(prefix.size()));
                if (!redirected || redirected->kind != bionic::vfs::PathKind::disk) {
                    fail(2);
                    return std::nullopt;
                }
                routed->host = redirected->host;
                break;
            }
            prefix = prefix.substr(0, prefix.find_last_of('/'));
        }
    }
    return routed;
}

std::optional<bionic::vfs::RoutedPath> resolve_disk_mutation(int dirfd, const char* path) {
    if (!path || *path == '\0') {
        fail(path ? 2 : 14);
        return std::nullopt;
    }
    auto routed = resolve_path(dirfd, path);
    if (routed && routed->kind != bionic::vfs::PathKind::disk) {
        fail(30);
        return std::nullopt;
    }
    return routed;
}

std::atomic<uint32_t> creation_mask{0022};

bool trace_database_open(std::string_view path) noexcept {
    constexpr std::string_view suffixes[] = {".db", ".db-wal", ".db-shm", ".db-journal",
                                              "-wal", "-shm", "-journal"};
    const bool database_file = std::any_of(std::begin(suffixes), std::end(suffixes),
        [path](std::string_view suffix) { return path.ends_with(suffix); }) ||
        path.find("/databases/") != path.npos || path.find("/no_backup/") != path.npos;
    if (!database_file) return false;
    wchar_t enabled[2]{};
    return GetEnvironmentVariableW(L"WINAND_VFS_TRACE", enabled, 2) == 1 && enabled[0] == L'1';
}

#if !defined(NDEBUG)
bool trace_binder_transactions() noexcept {
    static const bool enabled = [] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"WINAND_BINDER_TRACE", value, 2) == 1 &&
               value[0] == L'1';
    }();
    return enabled;
}
#endif

void report_database_open(std::string_view path, std::wstring_view host_path,
                          int flags, DWORD access,
                          DWORD disposition, DWORD error) noexcept {
    if (!trace_database_open(path)) return;
    std::fprintf(stderr,
        "[WinAnd VFS] database open path=%.*s host=%.*ls flags=0x%08x access=0x%08lx disposition=%lu result=%s win32=%lu\n",
        static_cast<int>(path.size()), path.data(), static_cast<int>(host_path.size()), host_path.data(),
        static_cast<unsigned>(flags),
        static_cast<unsigned long>(access), static_cast<unsigned long>(disposition),
        error ? "failed" : "ok", static_cast<unsigned long>(error));
    std::fflush(stderr);
}

DWORD creation_attributes(uint32_t mode) {
    return (mode & ~creation_mask.load(std::memory_order_relaxed) & 0222)
        ? FILE_ATTRIBUTE_NORMAL : FILE_ATTRIBUTE_READONLY;
}

int open_path(int dirfd, const char* path, int flags, uint32_t mode) {
    if (!path) return fail(14);
    if (*path == '\0') return fail(2);
    constexpr int supported = O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC | O_APPEND |
                              O_LARGEFILE | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    if ((flags & O_ACCMODE) == O_ACCMODE || (flags & ~supported)) return fail(22);

    auto routed = resolve_path(dirfd, path);
    if (!routed) return -1;
    const bool trailing_slash = std::string_view(path).ends_with('/');
    const bool no_follow = (flags & O_NOFOLLOW) && !trailing_slash;
    const bool exclusive_create = (flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL);

    auto file = std::make_shared<FileDescription>();
    file->flags = flags;
    file->guest_path = std::move(routed->guest);
    if (routed->kind != bionic::vfs::PathKind::disk && virtual_directory(file->guest_path)) {
        if ((flags & O_CREAT) && (flags & O_EXCL)) return fail(17);
        if (no_follow && file->guest_path == "/proc/self") return fail(40);
        if ((flags & O_ACCMODE) != O_RDONLY || (flags & (O_TRUNC | O_CREAT))) return fail(21);
        file->directory = true;
        file->kind = NodeKind::virtual_directory;
        return descriptors().insert(std::move(file));
    }
    if (routed->kind == bionic::vfs::PathKind::device) {
        if (file->guest_path == "/dev/null") file->kind = NodeKind::null_device;
        else if (file->guest_path == "/dev/random" || file->guest_path == "/dev/urandom") {
            file->kind = NodeKind::random;
        } else if (file->guest_path == "/dev/binder" || file->guest_path == "/dev/hwbinder" ||
                   file->guest_path == "/dev/vndbinder") {
            if ((flags & O_ACCMODE) != O_RDWR) return fail(13);
            HMODULE bionic_module = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(&open_path), &bionic_module)) return fail(5);
            std::wstring module_path(32768, L'\0');
            const DWORD module_length = GetModuleFileNameW(bionic_module, module_path.data(),
                static_cast<DWORD>(module_path.size()));
            if (!module_length || module_length >= module_path.size()) return fail(36);
            module_path.resize(module_length);
            const std::filesystem::path binary_directory(module_path);
            const auto runtime_directory = binary_directory.parent_path().parent_path();
            const auto broker_executable = binary_directory.parent_path() / L"winandsys.exe";
            try {
                file->broker_lease = std::make_shared<winand::ipc::BrokerLease>(
                    winand::ipc::BrokerLease::Connect(runtime_directory, broker_executable));
            } catch (const std::bad_alloc&) {
                throw;
            } catch (...) {
                return fail(5);
            }
            file->kind = NodeKind::binder;
        } else if (is_ashmem_device(file->guest_path)) {
            file->kind = NodeKind::ashmem;
            file->ashmem = std::make_unique<Ashmem>();
            file->ashmem->shared_object_id =
                next_ashmem_shared_object_id.fetch_add(1, std::memory_order_relaxed);
        } else return fail(2);
        if ((flags & O_DIRECTORY) || std::string_view(path).ends_with('/')) return fail(20);
        if ((flags & O_CREAT) && (flags & O_EXCL)) return fail(17);
        return descriptors().insert(std::move(file));
    }
    if (routed->kind == bionic::vfs::PathKind::proc) {
        if ((flags & O_CREAT) && (flags & O_EXCL)) return fail(17);
        if (auto target = bionic::vfs::proc_executable(file->guest_path)) {
            if (trailing_slash) return fail(20);
            if (no_follow) return fail(40);
            if ((flags & O_ACCMODE) != O_RDONLY || (flags & O_TRUNC)) return fail(26);
            if (!target->starts_with("/mnt/")) return fail(2);
            return open_path(AT_FDCWD, target->c_str(), flags & ~O_CREAT, 0);
        }
        auto snapshot = bionic::vfs::proc_snapshot(file->guest_path);
        if (!snapshot) return fail(2);
        if ((flags & O_DIRECTORY) || std::string_view(path).ends_with('/')) return fail(20);
        if ((flags & O_ACCMODE) != O_RDONLY || (flags & O_TRUNC)) return fail(13);
        file->kind = NodeKind::snapshot;
        file->snapshot = std::move(*snapshot);
        return descriptors().insert(std::move(file));
    }

    const int access_mode = flags & O_ACCMODE;
    DWORD desired = 0;
    if (access_mode != O_WRONLY) desired |= GENERIC_READ;
    if (access_mode != O_RDONLY) desired |= GENERIC_WRITE;
    const bool directory_required = (flags & O_DIRECTORY) || trailing_slash;
    if (directory_required && (flags & O_CREAT)) return fail(22);
    DWORD disposition = OPEN_EXISTING;
    if (exclusive_create) {
        disposition = CREATE_NEW;
    } else if (flags & O_CREAT) {
        disposition = OPEN_ALWAYS;
    }
    DWORD attributes = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_POSIX_SEMANTICS;
    if (flags & O_CREAT) attributes |= creation_attributes(mode);
    if (no_follow) attributes |= FILE_FLAG_OPEN_REPARSE_POINT;
    const bool truncate_after_open = (flags & O_TRUNC) && !exclusive_create;
    if (truncate_after_open) desired |= GENERIC_WRITE;
    file->handle = CreateFileW(routed->host.c_str(), desired,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               disposition, attributes, nullptr);
    const DWORD open_error = file->handle == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    report_database_open(file->guest_path, routed->host, flags, desired, disposition, open_error);
    if (open_error != ERROR_SUCCESS) return fail(windows_error(open_error));

    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file->handle, &info)) return fail(windows_error(GetLastError()));
    if (no_follow && (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        FILE_ATTRIBUTE_TAG_INFO tag{};
        if (!GetFileInformationByHandleEx(file->handle, FileAttributeTagInfo, &tag, sizeof(tag)))
            return fail(windows_error(GetLastError()));
        if (IsReparseTagNameSurrogate(tag.ReparseTag)) return fail(40);
    }
    file->directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (directory_required && !file->directory) return fail(20);
    if (file->directory && access_mode != O_RDONLY) return fail(21);
    if (truncate_after_open) {
        if (file->directory) return fail(21);
        bionic::vfs::MappedFileMutationGuard mutation(file->handle);
        if (!mutation) return fail(mutation.error());
        FILE_END_OF_FILE_INFO end{};
        if (!SetFileInformationByHandle(file->handle, FileEndOfFileInfo, &end, sizeof(end)))
            return fail(windows_error(GetLastError()));
    }
    return descriptors().insert(std::move(file));
}

constexpr size_t max_io = 0x7ffff000;
std::mutex append_mutex;
std::atomic<uint64_t> next_pipe_inode{1};

int64_t read_pipe(const FileDescription& file, void* buffer, size_t length) {
    auto& pipe = *file.pipe;
    std::unique_lock lock(pipe.mutex);
    const auto ready = [&] { return pipe.size != 0 || !pipe.writer; };
    if ((file.flags & O_NONBLOCK) && !ready()) return fail(11);
    pipe.changed.wait(lock, ready);
    if (pipe.size == 0) return 0;
    const size_t copied = (std::min)(pipe.size, length);
    const size_t segment = (std::min)(copied, Pipe::capacity - pipe.head);
    std::memcpy(buffer, pipe.buffer.data() + pipe.head, segment);
    std::memcpy(static_cast<unsigned char*>(buffer) + segment, pipe.buffer.data(), copied - segment);
    pipe.head = (pipe.head + copied) % Pipe::capacity;
    pipe.size -= copied;
    lock.unlock();
    pipe.changed.notify_all();
    notify_poll();
    return static_cast<int64_t>(copied);
}

int64_t write_pipe(const FileDescription& file, const void* buffer, size_t length) {
    auto& pipe = *file.pipe;
    const bool nonblocking = (file.flags & O_NONBLOCK) != 0;
    const size_t required = length <= Pipe::atomic_write ? length : 1;
    size_t written = 0;
    std::unique_lock lock(pipe.mutex);
    while (written < length) {
        const auto ready = [&] { return !pipe.reader || Pipe::capacity - pipe.size >= required; };
        if (nonblocking && !ready()) {
            return written ? static_cast<int64_t>(written) : fail(11);
        }
        pipe.changed.wait(lock, ready);
        if (!pipe.reader) return written ? static_cast<int64_t>(written) : fail(32);
        const size_t tail = (pipe.head + pipe.size) % Pipe::capacity;
        const size_t copied = (std::min)(length - written, Pipe::capacity - pipe.size);
        const size_t segment = (std::min)(copied, Pipe::capacity - tail);
        const auto* source = static_cast<const unsigned char*>(buffer) + written;
        std::memcpy(pipe.buffer.data() + tail, source, segment);
        std::memcpy(pipe.buffer.data(), source + segment, copied - segment);
        pipe.size += copied;
        written += copied;
        pipe.changed.notify_all();
        notify_poll();
        if (nonblocking) break;
    }
    return static_cast<int64_t>(written);
}

constexpr eventfd_t event_maximum = UINT64_MAX - 1;

int64_t read_event(const FileDescription& file, void* buffer, size_t length) {
    if (length < sizeof(eventfd_t)) return fail(22);
    auto& event = *file.event;
    std::unique_lock lock(event.mutex);
    const auto ready = [&] { return event.count != 0; };
    if ((file.flags & O_NONBLOCK) && !ready()) return fail(11);
    event.changed.wait(lock, ready);
    const eventfd_t value = event.semaphore ? 1 : event.count;
    event.count -= value;
    std::memcpy(buffer, &value, sizeof(value));
    lock.unlock();
    event.changed.notify_all();
    notify_poll();
    return sizeof(value);
}

int64_t write_event(const FileDescription& file, const void* buffer, size_t length) {
    if (length < sizeof(eventfd_t)) return fail(22);
    eventfd_t value;
    std::memcpy(&value, buffer, sizeof(value));
    if (value > event_maximum) return fail(22);
    auto& event = *file.event;
    std::unique_lock lock(event.mutex);
    const auto ready = [&] { return value <= event_maximum - event.count; };
    if ((file.flags & O_NONBLOCK) && !ready()) return fail(11);
    event.changed.wait(lock, ready);
    event.count += value;
    lock.unlock();
    event.changed.notify_all();
    notify_poll();
    return sizeof(value);
}

short poll_events(const FileDescription& file, short requested, bool& native_wait);

static_assert(sizeof(epoll_event) == 12 && alignof(epoll_event) == 1);
static_assert(offsetof(epoll_event, data) == 4);

uint32_t registration_events(const EpollRegistration& registration, bool& native_wait) {
    if (!registration.enabled) return 0;
    const auto file = registration.file.lock();
    if (!file) return 0;
    return static_cast<uint32_t>(poll_events(*file, static_cast<short>(registration.event.events),
                                             native_wait));
}

constexpr int64_t nanos_per_second = 1000000000;

bool timer_nanoseconds(const bionic_timespec& time, int64_t& result) {
    if (time.tv_sec < 0 || time.tv_nsec < 0 || time.tv_nsec >= nanos_per_second ||
        time.tv_sec > (INT64_MAX - time.tv_nsec) / nanos_per_second) return false;
    result = time.tv_sec * nanos_per_second + time.tv_nsec;
    return true;
}

int64_t timer_now(int clock) {
    bionic_timespec value{};
    int64_t result;
    return clock_gettime(clock, &value) == 0 && timer_nanoseconds(value, result) ? result : -1;
}

bionic_itimerspec timer_snapshot(const Timer& timer, int64_t now) {
    const auto split = [](int64_t nanos) {
        return bionic_timespec{nanos / nanos_per_second, nanos % nanos_per_second};
    };
    int64_t left = 0;
    if (timer.deadline > now) left = timer.deadline - now;
    else if (timer.deadline && timer.interval)
        left = timer.interval - (now - timer.deadline) % timer.interval;
    return {split(timer.interval), split(left)};
}

int64_t read_timer(FileDescription& file, void* buffer, size_t size) {
    if (size < sizeof(uint64_t)) return fail(22);
    if (!buffer) return fail(14);
    auto& timer = *file.timer;
    std::unique_lock lock(timer.mutex);
    for (;;) {
        const int64_t now = timer_now(timer.deadline_clock);
        if (now < 0) return fail(75);
        if (timer.deadline && now >= timer.deadline) {
            uint64_t count = 1;
            if (timer.interval) {
                const auto elapsed = now - timer.deadline;
                count += static_cast<uint64_t>(elapsed / timer.interval);
                const auto remaining = timer.interval - elapsed % timer.interval;
                timer.deadline = remaining <= INT64_MAX - now ? now + remaining : 0;
            } else {
                timer.deadline = 0;
            }
            std::memcpy(buffer, &count, sizeof(count));
            return sizeof(count);
        }
        if (file.flags & O_NONBLOCK) return fail(11);
        if (!timer.deadline) timer.changed.wait(lock);
        else timer.changed.wait_for(lock, std::chrono::nanoseconds(
            (std::min)(timer.deadline - now, nanos_per_second)));
    }
}

void enqueue_watch_event(Inotify& state, int wd, uint32_t mask, uint32_t cookie,
                         const wchar_t* name = nullptr, int length = 0) {
    constexpr size_t queue_limit = 4096;
    if (state.events.size() >= queue_limit) {
        if (state.events.size() == queue_limit) {
            const inotify_event overflow{-1, IN_Q_OVERFLOW, 0, 0};
            std::vector<char> record(sizeof(overflow));
            std::memcpy(record.data(), &overflow, sizeof(overflow));
            state.events.push_back(std::move(record));
        }
        return;
    }
    int bytes = 0;
    if (length) {
        bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, length, nullptr, 0, nullptr, nullptr);
        if (!bytes) return;
    }
    const auto padded = bytes ? (static_cast<uint32_t>(bytes) + 4) & ~3u : 0;
    const inotify_event header{wd, mask, cookie, padded};
    std::vector<char> record(sizeof(header) + padded, '\0');
    std::memcpy(record.data(), &header, sizeof(header));
    if (bytes) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, length,
        record.data() + sizeof(header), bytes, nullptr, nullptr);
    state.events.push_back(std::move(record));
}

void collect_watch_events(Inotify& state) {
    for (auto it = state.watches.begin(); it != state.watches.end();) {
        const auto wd = it->first;
        auto& watch = *it->second;
        if (WaitForSingleObject(watch.io.hEvent, 0) != WAIT_OBJECT_0) { ++it; continue; }
        DWORD bytes = 0;
        const bool completed = GetOverlappedResult(watch.directory, &watch.io, &bytes, FALSE) != FALSE;
        if (!completed && GetLastError() == ERROR_IO_INCOMPLETE) { ++it; continue; }
        watch.pending = false;
        if (!completed) {
            enqueue_watch_event(state, wd, IN_IGNORED, 0);
            it = state.watches.erase(it);
            continue;
        }
        if (!bytes) enqueue_watch_event(state, -1, IN_Q_OVERFLOW, 0);
        for (size_t position = 0; position + offsetof(FILE_NOTIFY_INFORMATION, FileName) <= bytes;) {
            const auto* event = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(watch.buffer.data() + position);
            if (event->FileNameLength % sizeof(wchar_t) ||
                event->FileNameLength > bytes - position - offsetof(FILE_NOTIFY_INFORMATION, FileName)) break;
            uint32_t mask = 0, cookie = 0;
            switch (event->Action) {
            case FILE_ACTION_ADDED: mask = IN_CREATE; break;
            case FILE_ACTION_REMOVED: mask = IN_DELETE; break;
            case FILE_ACTION_MODIFIED: mask = IN_MODIFY | IN_ATTRIB; break;
            case FILE_ACTION_RENAMED_OLD_NAME:
                mask = IN_MOVED_FROM;
                if (!++state.next_cookie) ++state.next_cookie;
                cookie = watch.rename_cookie = state.next_cookie;
                break;
            case FILE_ACTION_RENAMED_NEW_NAME:
                mask = IN_MOVED_TO;
                cookie = watch.rename_cookie;
                watch.rename_cookie = 0;
                break;
            }
            if (mask & watch.mask) enqueue_watch_event(state, wd, mask & watch.mask, cookie,
                event->FileName, static_cast<int>(event->FileNameLength / sizeof(wchar_t)));
            if (!event->NextEntryOffset || event->NextEntryOffset % alignof(DWORD) ||
                event->NextEntryOffset > bytes - position) break;
            position += event->NextEntryOffset;
        }
        if (!watch.start()) {
            enqueue_watch_event(state, wd, IN_IGNORED, 0);
            it = state.watches.erase(it);
        } else {
            ++it;
        }
    }
}

int64_t read_inotify(FileDescription& file, void* buffer, size_t size) {
    if (size < sizeof(inotify_event)) return fail(22);
    if (!buffer) return fail(14);
    auto& state = *file.inotify;
    std::unique_lock lock(state.mutex);
    while (state.events.empty()) {
        collect_watch_events(state);
        if (!state.events.empty()) break;
        if (file.flags & O_NONBLOCK) return fail(11);
        if (state.watches.empty()) state.changed.wait(lock);
        else state.changed.wait_for(lock, std::chrono::milliseconds(25));
    }
    size_t copied = 0;
    while (!state.events.empty() && state.events.front().size() <= size - copied) {
        const auto& event = state.events.front();
        std::memcpy(static_cast<char*>(buffer) + copied, event.data(), event.size());
        copied += event.size();
        state.events.pop_front();
    }
    return copied ? static_cast<int64_t>(copied) : fail(22);
}

short poll_events(const FileDescription& file, short requested, bool& native_wait) {
    constexpr short readable = POLLIN | POLLRDNORM;
    constexpr short writable = POLLOUT | POLLWRNORM;
    short events = 0;
    if (file.epoll) {
        if (!(requested & readable)) return 0;
        std::lock_guard lock(file.epoll->mutex);
        for (const auto& registration : file.epoll->registered) {
            if (registration_events(registration, native_wait)) return requested & readable;
        }
        return 0;
    }
    if (file.socket) {
        native_wait = true;
        return bionic::vfs::socket_poll(*file.socket, requested);
    }
    if (file.kind == NodeKind::process) {
        switch (WaitForSingleObject(file.handle, 0)) {
        case WAIT_OBJECT_0: return requested & readable;
        case WAIT_TIMEOUT: native_wait = true; return 0;
        default: return POLLERR;
        }
    }
    if (file.inotify) {
        std::lock_guard lock(file.inotify->mutex);
        collect_watch_events(*file.inotify);
        if (!file.inotify->events.empty()) events |= readable;
        else if (!file.inotify->watches.empty()) native_wait = true;
    } else if (file.timer) {
        std::lock_guard lock(file.timer->mutex);
        if (file.timer->deadline) {
            if (timer_now(file.timer->deadline_clock) >= file.timer->deadline) events |= readable;
            else native_wait = true;
        }
    } else if (file.pipe) {
        std::lock_guard lock(file.pipe->mutex);
        if ((file.flags & O_ACCMODE) == O_RDONLY) {
            if (file.pipe->size) events |= readable;
            if (!file.pipe->writer) events |= POLLHUP;
        } else {
            if (file.pipe->size < Pipe::capacity) events |= writable;
            if (!file.pipe->reader) events |= POLLERR;
        }
    } else if (file.event) {
        std::lock_guard lock(file.event->mutex);
        if (file.event->count) events |= readable;
        if (file.event->count < event_maximum) events |= writable;
    } else if (file.kind == NodeKind::handle && GetFileType(file.handle) == FILE_TYPE_PIPE) {
        if ((file.flags & O_ACCMODE) != O_WRONLY) {
            native_wait = true;
            DWORD available = 0;
            if (PeekNamedPipe(file.handle, nullptr, 0, nullptr, &available, nullptr)) {
                if (available) events |= readable;
            } else if (GetLastError() == ERROR_BROKEN_PIPE) {
                events |= POLLHUP;
            } else {
                events |= POLLERR;
            }
        }
        if ((file.flags & O_ACCMODE) != O_RDONLY) events |= writable;
    } else {
        events = readable | writable;
    }
    return events & (requested | POLLERR | POLLHUP | POLLNVAL);
}

int wait_for_poll_change(uint32_t& revision, ULONGLONG started, int timeout, bool native_wait) {
    DWORD remaining = INFINITE;
    if (timeout >= 0) {
        const auto elapsed = GetTickCount64() - started;
        if (elapsed >= static_cast<uint64_t>(timeout)) return 0;
        remaining = static_cast<DWORD>(timeout - elapsed);
    }
    if (native_wait) remaining = (std::min)(remaining, DWORD{25});
    if (!WaitOnAddress(&poll_revision, &revision, sizeof(revision), remaining) &&
        GetLastError() != ERROR_TIMEOUT) return fail(22);
    return 1;
}

size_t copy_snapshot(const FileDescription& file, void* buffer, size_t length, int64_t offset) {
    const auto position = static_cast<size_t>(offset);
    if (position >= file.snapshot.size()) return 0;
    const size_t copied = (std::min)(length, file.snapshot.size() - position);
    std::memcpy(buffer, file.snapshot.data() + position, copied);
    return copied;
}

int64_t positioned_io(int fd, void* output, const void* input, size_t size, int64_t offset,
                       bool writing) {
    if (offset < 0) return fail(22);
    const auto file = descriptors().get(fd);
    if (!file || (file->flags & O_ACCMODE) == (writing ? O_RDONLY : O_WRONLY)) return fail(9);
    if (file->directory) return fail(21);
    const auto length = static_cast<DWORD>((std::min)(size, max_io));
    if (length && !(writing ? input : output)) return fail(14);
    if (file->kind == NodeKind::null_device) return writing ? static_cast<int64_t>(length) : 0;
    if (file->kind == NodeKind::random) {
        if (writing || length == 0) return length;
        return getrandom(output, length, 0);
    }
    if (file->kind == NodeKind::snapshot) {
        return length ? static_cast<int64_t>(copy_snapshot(*file, output, length, offset)) : 0;
    }
    if (file->kind != NodeKind::handle || GetFileType(file->handle) != FILE_TYPE_DISK) {
        return fail(29);
    }
    if (!length) return 0;

    // Synchronous Win32 handles have one file pointer. Serialize the temporary
    // seek with every sequential operation on the shared open description.
    std::lock_guard lock(file->io);
    std::unique_lock append(append_mutex, std::defer_lock);
    const bool at_end = writing && (file->flags & O_APPEND);
    if (at_end) append.lock();
    LARGE_INTEGER saved;
    LARGE_INTEGER target;
    target.QuadPart = at_end ? 0 : offset;
    if (!SetFilePointerEx(file->handle, {}, &saved, FILE_CURRENT) ||
        !SetFilePointerEx(file->handle, target, nullptr, at_end ? FILE_END : FILE_BEGIN)) {
        return fail(windows_error(GetLastError()));
    }
    DWORD transferred = 0;
    BOOL ok = FALSE;
    DWORD io_error = ERROR_SUCCESS;
    if (writing) {
        bionic::vfs::MappedFileMutationGuard mutation(file->handle);
        if (!mutation) {
            SetFilePointerEx(file->handle, saved, nullptr, FILE_BEGIN);
            return fail(mutation.error());
        }
        ok = WriteFile(file->handle, input, length, &transferred, nullptr);
        if (!ok) io_error = GetLastError();
    } else {
        ok = ReadFile(file->handle, output, length, &transferred, nullptr);
        if (!ok) io_error = GetLastError();
    }
    if (!SetFilePointerEx(file->handle, saved, nullptr, FILE_BEGIN)) {
        return fail(windows_error(GetLastError()));
    }
    if (ok) return transferred;
    if (!writing && io_error == ERROR_HANDLE_EOF) return 0;
    return fail(windows_error(io_error));
}

static_assert(sizeof(struct stat) == 144 && alignof(struct stat) == 8);
static_assert(sizeof(struct stat64) == sizeof(struct stat));
static_assert(offsetof(struct stat, st_mode) == 24);
static_assert(offsetof(struct stat, st_rdev) == 40);
static_assert(offsetof(struct stat, st_size) == 48);
static_assert(offsetof(struct stat, st_atim) == 72);
static_assert(offsetof(struct stat, st_mtim) == 88);
static_assert(offsetof(struct stat, st_ctim) == 104);

bionic_timespec guest_time(LARGE_INTEGER time) {
    constexpr int64_t epoch = 116444736000000000;
    constexpr int64_t ticks_per_second = 10000000;
    const int64_t ticks = time.QuadPart - epoch;
    auto seconds = ticks / ticks_per_second;
    auto remainder = ticks % ticks_per_second;
    if (remainder < 0) {
        --seconds;
        remainder += ticks_per_second;
    }
    return {seconds, remainder * 100};
}

struct FileTimes {
    FILETIME values[2]{};
    bool omit[2]{};

    int load(const bionic_timespec* times) {
        constexpr int64_t epoch_seconds = 11644473600;
        constexpr uint64_t ticks_per_second = 10000000;
        FILETIME now{};
        if (!times || times[0].tv_nsec == UTIME_NOW || times[1].tv_nsec == UTIME_NOW) {
            GetSystemTimePreciseAsFileTime(&now);
        }
        for (int index = 0; index < 2; ++index) {
            if (!times || times[index].tv_nsec == UTIME_NOW) {
                values[index] = now;
            } else if (times[index].tv_nsec == UTIME_OMIT) {
                omit[index] = true;
            } else {
                const auto& time = times[index];
                if (time.tv_nsec < 0 || time.tv_nsec >= 1000000000) return fail(22);
                const auto ticks = static_cast<uint64_t>(time.tv_nsec / 100);
                if (time.tv_sec < -epoch_seconds ||
                    time.tv_sec > static_cast<int64_t>((uint64_t{INT64_MAX} - ticks) /
                                                       ticks_per_second) - epoch_seconds) {
                    return fail(75);
                }
                const auto windows_time = static_cast<uint64_t>(time.tv_sec + epoch_seconds) *
                                          ticks_per_second + ticks;
                values[index] = {static_cast<DWORD>(windows_time),
                                 static_cast<DWORD>(windows_time >> 32)};
            }
        }
        return 0;
    }

    bool apply(HANDLE handle) const {
        return SetFileTime(handle, nullptr, omit[0] ? nullptr : &values[0],
                           omit[1] ? nullptr : &values[1]) != FALSE;
    }
};

int stat_handle(HANDLE handle, struct stat& result) {
    switch (GetFileType(handle)) {
    case FILE_TYPE_CHAR:
        result.st_mode = S_IFCHR | 0666;
        return 0;
    case FILE_TYPE_PIPE:
        result.st_mode = S_IFIFO | 0600;
        return 0;
    case FILE_TYPE_DISK:
        break;
    default:
        return fail(9);
    }

    BY_HANDLE_FILE_INFORMATION identity{};
    FILE_BASIC_INFO basic{};
    FILE_STANDARD_INFO standard{};
    if (!GetFileInformationByHandle(handle, &identity) ||
        !GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic)) ||
        !GetFileInformationByHandleEx(handle, FileStandardInfo, &standard, sizeof(standard))) {
        return fail(windows_error(GetLastError()));
    }
    result.st_dev = identity.dwVolumeSerialNumber;
    result.st_uid = getuid();
    result.st_gid = getgid();
    result.st_ino = (uint64_t{identity.nFileIndexHigh} << 32) | identity.nFileIndexLow;
    result.st_nlink = standard.NumberOfLinks;
    result.st_mode = standard.Directory ? S_IFDIR | 0555 : S_IFREG | 0444;
    if (!(basic.FileAttributes & FILE_ATTRIBUTE_READONLY)) result.st_mode |= 0222;
    if (basic.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        FILE_ATTRIBUTE_TAG_INFO tag{};
        if (GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag, sizeof(tag)) &&
            tag.ReparseTag == IO_REPARSE_TAG_SYMLINK) {
            result.st_mode = S_IFLNK | 0777;
        }
    }
    result.st_size = standard.EndOfFile.QuadPart;
    result.st_blksize = 4096;
    result.st_blocks = standard.AllocationSize.QuadPart / 512;
    result.st_atim = guest_time(basic.LastAccessTime);
    result.st_mtim = guest_time(basic.LastWriteTime);
    result.st_ctim = guest_time(basic.ChangeTime);
    return 0;
}

int stat_virtual(std::string_view path, NodeKind kind, struct stat& result) {
    result.st_nlink = 1;
    result.st_blksize = 4096;
    if (kind == NodeKind::socket) {
        result.st_mode = S_IFSOCK | 0777;
    } else if (kind == NodeKind::event || kind == NodeKind::timer || kind == NodeKind::inotify ||
               kind == NodeKind::epoll || kind == NodeKind::process) {
        result.st_mode = 0600;
    } else if (kind == NodeKind::pipe) {
        result.st_mode = S_IFIFO | 0600;
    } else if (kind == NodeKind::virtual_directory) {
        result.st_mode = S_IFDIR | 0555;
        result.st_nlink = 2;
    } else if (kind == NodeKind::snapshot) {
        result.st_mode = S_IFREG | 0444;
    } else {
        result.st_mode = S_IFCHR | 0666;
        // Linux's memory devices use major 1.
        if (kind != NodeKind::ashmem) {
            result.st_rdev = 0x100 | (path == "/dev/null" ? 3 : path == "/dev/random" ? 8 : 9);
        }
    }
    return 0;
}

int stat_descriptor(int fd, struct stat& result) {
    const auto file = descriptors().get(fd);
    if (!file) return fail(9);
    if (file->kind == NodeKind::handle) return stat_handle(file->handle, result);
    if (file->pipe) result.st_ino = file->pipe->inode;
    return stat_virtual(file->guest_path, file->kind, result);
}

int stat_path(int dirfd, const char* path, struct stat& result, int flags) {
    if (flags & ~(AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW)) return fail(22);
    if ((!path || *path == '\0') && (flags & AT_EMPTY_PATH) && dirfd != AT_FDCWD) {
        return stat_descriptor(dirfd, result);
    }
    if (path && *path == '\0' && (flags & AT_EMPTY_PATH)) {
        return stat_path(AT_FDCWD, ".", result, flags & ~AT_EMPTY_PATH);
    }
    if (!path) return fail(14);
    if (*path == '\0') return fail(2);
    auto routed = resolve_path(dirfd, path);
    if (!routed) return -1;
    const bool must_be_directory = std::string_view(path).ends_with('/');
    if (routed->kind != bionic::vfs::PathKind::disk && virtual_directory(routed->guest)) {
        return stat_virtual(routed->guest, NodeKind::virtual_directory, result);
    }
    if (routed->kind == bionic::vfs::PathKind::proc) {
        if (const auto target = bionic::vfs::proc_executable(routed->guest)) {
            if (must_be_directory) return fail(20);
            if (!(flags & AT_SYMLINK_NOFOLLOW)) return stat_path(AT_FDCWD, target->c_str(), result, 0);
            result.st_mode = S_IFLNK | 0777;
            result.st_nlink = 1;
            result.st_size = static_cast<int64_t>(target->size());
            result.st_blksize = 4096;
            return 0;
        }
        if (!bionic::vfs::proc_snapshot(routed->guest)) return fail(2);
        if (must_be_directory) return fail(20);
        return stat_virtual(routed->guest, NodeKind::snapshot, result);
    }
    if (routed->kind == bionic::vfs::PathKind::device) {
        const bool is_null = routed->guest == "/dev/null";
        const bool is_ashmem = is_ashmem_device(routed->guest);
        const bool is_binder = routed->guest == "/dev/binder" ||
            routed->guest == "/dev/hwbinder" || routed->guest == "/dev/vndbinder";
        if (!is_null && !is_ashmem && routed->guest != "/dev/random" &&
            routed->guest != "/dev/urandom" && !is_binder) {
            return fail(2);
        }
        if (must_be_directory) return fail(20);
        return stat_virtual(routed->guest, is_binder ? NodeKind::binder :
                            is_ashmem ? NodeKind::ashmem :
                            is_null ? NodeKind::null_device : NodeKind::random, result);
    }

    FileDescription file;
    DWORD attributes = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_POSIX_SEMANTICS;
    if (!must_be_directory && (flags & AT_SYMLINK_NOFOLLOW)) {
        attributes |= FILE_FLAG_OPEN_REPARSE_POINT;
    }
    file.handle = CreateFileW(routed->host.c_str(), FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, attributes, nullptr);
    if (file.handle == INVALID_HANDLE_VALUE) return fail(windows_error(GetLastError()));
    const int status = stat_handle(file.handle, result);
    if (status == 0 && must_be_directory && !S_ISDIR(result.st_mode)) return fail(20);
    return status;
}

int check_virtual_access(const struct stat& info, int mode) {
    return (static_cast<unsigned>(mode) & ~(info.st_mode >> 6)) ? fail(13) : 0;
}

int access_path(int dirfd, const char* path, int mode, int flags) {
    if ((mode & ~(R_OK | W_OK | X_OK)) ||
        (flags & ~(AT_EACCESS | AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH))) return fail(22);
    if (!path) return fail(14);

    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    DWORD desired = FILE_READ_ATTRIBUTES;
    if (mode & R_OK) desired |= FILE_READ_DATA;
    if (mode & W_OK) desired |= FILE_WRITE_DATA;
    if (mode & X_OK) desired |= FILE_EXECUTE;

    FileDescription checked;
    bool must_be_directory = false;
    if (*path == '\0') {
        if (!(flags & AT_EMPTY_PATH)) return fail(2);
        if (dirfd == AT_FDCWD) return access_path(AT_FDCWD, ".", mode, flags & ~AT_EMPTY_PATH);
        const auto file = descriptors().get(dirfd);
        if (!file) return fail(9);
        if (mode == F_OK) return 0;
        if (file->kind != NodeKind::handle) {
            struct stat info{};
            stat_virtual(file->guest_path, file->kind, info);
            return check_virtual_access(info, mode);
        }
        checked.handle = ReOpenFile(file->handle, desired, share, FILE_FLAG_BACKUP_SEMANTICS);
    } else {
        const auto routed = resolve_path(dirfd, path);
        if (!routed) return -1;
        must_be_directory = std::string_view(path).ends_with('/');
        if (routed->kind != bionic::vfs::PathKind::disk) {
            if (routed->kind == bionic::vfs::PathKind::proc && !must_be_directory &&
                !(flags & AT_SYMLINK_NOFOLLOW)) {
                if (const auto target = bionic::vfs::proc_executable(routed->guest)) {
                    return access_path(AT_FDCWD, target->c_str(), mode, flags);
                }
            }
            struct stat info{};
            const int status = stat_path(dirfd, path, info, flags & AT_SYMLINK_NOFOLLOW);
            return status == 0 ? check_virtual_access(info, mode) : status;
        }
        DWORD attributes = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_POSIX_SEMANTICS;
        if (!must_be_directory && (flags & AT_SYMLINK_NOFOLLOW)) {
            FileDescription link;
            attributes |= FILE_FLAG_OPEN_REPARSE_POINT;
            link.handle = CreateFileW(routed->host.c_str(), FILE_READ_ATTRIBUTES, share, nullptr,
                                      OPEN_EXISTING, attributes, nullptr);
            if (link.handle == INVALID_HANDLE_VALUE) return fail(windows_error(GetLastError()));
            FILE_ATTRIBUTE_TAG_INFO tag{};
            if (GetFileInformationByHandleEx(link.handle, FileAttributeTagInfo, &tag, sizeof(tag)) &&
                tag.ReparseTag == IO_REPARSE_TAG_SYMLINK) return 0;
        }
        checked.handle = CreateFileW(routed->host.c_str(), desired, share, nullptr, OPEN_EXISTING,
                                     attributes, nullptr);
    }
    if (checked.handle == INVALID_HANDLE_VALUE) return fail(windows_error(GetLastError()));
    FILE_BASIC_INFO info{};
    if (!GetFileInformationByHandleEx(checked.handle, FileBasicInfo, &info, sizeof(info))) {
        return fail(windows_error(GetLastError()));
    }
    const bool directory = (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (must_be_directory && !directory) return fail(20);
    if (!directory && (mode & W_OK) && (info.FileAttributes & FILE_ATTRIBUTE_READONLY)) {
        return fail(13);
    }
    return 0;
}

static_assert(sizeof(struct dirent) == 280 && alignof(struct dirent) == 8);
static_assert(sizeof(struct dirent64) == sizeof(struct dirent));
static_assert(offsetof(struct dirent, d_name) == 19);

void finish_dirent(DIR& directory, size_t length, uint64_t inode, unsigned char type) {
    auto& entry = directory.entry;
    entry.d_ino = inode;
    entry.d_off = ++directory.index;
    entry.d_reclen = static_cast<uint16_t>((offsetof(struct dirent, d_name) + length + 8) & ~size_t{7});
    entry.d_type = type;
    entry.d_name[length] = '\0';
}

bool read_virtual_dirent(DIR& directory) {
    struct Item {
        const char* name;
        unsigned char type;
    };
    const Item proc[] = {{"self", DT_LNK}, {"cpuinfo", DT_REG}, {"meminfo", DT_REG}};
    const Item process[] = {{"maps", DT_REG}, {"cmdline", DT_REG}, {"exe", DT_LNK}};
    const Item devices[] = {{"null", DT_CHR}, {"random", DT_CHR}, {"urandom", DT_CHR},
                            {"ashmem", DT_CHR}};
    const Item root[] = {{"mnt", DT_DIR}, {"storage", DT_DIR}, {"sdcard", DT_DIR},
                         {"data", DT_DIR}, {"system", DT_DIR}, {"apex", DT_DIR},
                         {"tmp", DT_DIR}, {"proc", DT_DIR}, {"dev", DT_DIR}};
    const Item storage[] = {{"emulated", DT_DIR}};
    const Item emulated[] = {{"0", DT_DIR}};
    const Item data[] = {{"data", DT_DIR}, {"user", DT_DIR}, {"local", DT_DIR}};
    const Item local[] = {{"tmp", DT_DIR}};
    const auto index = directory.index;
    Item item{};
    char drive_name[2]{};
    if (index < 2) {
        item = {index == 0 ? "." : "..", DT_DIR};
    } else if (index == 5 && directory.virtual_directory == proc_root) {
        auto& name = directory.entry.d_name;
        const auto pid = GetCurrentProcessId();
        const int length = std::snprintf(name, sizeof(name), "%lu", pid);
        finish_dirent(directory, static_cast<size_t>(length), index + 1, DT_DIR);
        return true;
    } else {
        const auto offset = static_cast<size_t>(index - 2);
        std::span<const Item> files;
        switch (directory.virtual_directory) {
        case proc_root: files = proc; break;
        case proc_process: files = process; break;
        case dev_root: files = devices; break;
        case guest_root: files = root; break;
        case storage_root: files = storage; break;
        case emulated_root:
        case user_root: files = emulated; break;
        case data_root: files = data; break;
        case local_root: files = local; break;
        case drives_root: {
            size_t ordinal = 0;
            for (unsigned drive = 0; drive < 26; ++drive) {
                if ((directory.drives & (1UL << drive)) && ordinal++ == offset) {
                    drive_name[0] = static_cast<char>('a' + drive);
                    break;
                }
            }
            if (!drive_name[0]) return false;
            item = {drive_name, DT_DIR};
            break;
        }
        }
        if (directory.virtual_directory != drives_root) {
            if (offset >= files.size()) return false;
            item = files[offset];
        }
    }
    const size_t length = std::strlen(item.name);
    std::memcpy(directory.entry.d_name, item.name, length);
    finish_dirent(directory, length, index + 1, item.type);
    return true;
}

bool read_disk_dirent(DIR& directory) {
    if (directory.eof) return false;
    if (directory.next == 0) {
        const auto type = directory.restart ? FileIdBothDirectoryRestartInfo : FileIdBothDirectoryInfo;
        if (!GetFileInformationByHandleEx(directory.scan, type, directory.buffer.data(),
                                          static_cast<DWORD>(directory.buffer.size()))) {
            const DWORD error = GetLastError();
            if (error == ERROR_NO_MORE_FILES || error == ERROR_FILE_NOT_FOUND) {
                directory.eof = true;
            } else {
                fail(windows_error(error));
            }
            return false;
        }
        directory.restart = false;
    }
    const auto* record = reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(
        directory.buffer.data() + directory.next);
    directory.next = record->NextEntryOffset ? directory.next + record->NextEntryOffset : 0;
    auto& name = directory.entry.d_name;
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, record->FileName,
        static_cast<int>(record->FileNameLength / sizeof(wchar_t)), name,
        static_cast<int>(sizeof(name) - 1), nullptr, nullptr);
    if (length == 0) {
        fail(GetLastError() == ERROR_INSUFFICIENT_BUFFER ? 36 : 84);
        return false;
    }
    const DWORD attributes = record->FileAttributes;
    const unsigned char type = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) ? DT_UNKNOWN :
                               (attributes & FILE_ATTRIBUTE_DIRECTORY) ? DT_DIR : DT_REG;
    finish_dirent(directory, static_cast<size_t>(length), record->FileId.QuadPart, type);
    return true;
}

bool next_dirent(DIR& directory) {
    return directory.virtual_directory ? read_virtual_dirent(directory) : read_disk_dirent(directory);
}

void reset_dirent(DIR& directory) {
    directory.restart = true;
    directory.eof = false;
    directory.next = 0;
    directory.index = 0;
}

template<typename Entry>
int read_dirent_copy(DIR* directory, Entry* entry, Entry** result) {
    if (!directory || !entry || !result) return 22;
    std::lock_guard lock(directory->mutex);
    const int saved = guest_errno;
    guest_errno = 0;
    const bool found = next_dirent(*directory);
    const int error = guest_errno;
    guest_errno = saved;
    *result = nullptr;
    if (found) {
        std::memcpy(entry, &directory->entry, sizeof(*entry));
        *result = entry;
    }
    return error;
}

} // namespace

extern "C" BIONIC_API int* __errno(void) {
    return &guest_errno;
}

extern "C" BIONIC_API int WinAndTakePendingActivityLaunchV1(
    wchar_t* package, uint32_t package_capacity,
    wchar_t* class_name, uint32_t class_capacity) {
    std::lock_guard lock(pending_activity_mutex);
    if (pending_activity_package.empty() || pending_activity_class.empty()) return 0;
    if (!package || !class_name || package_capacity <= pending_activity_package.size() ||
        class_capacity <= pending_activity_class.size()) return -1;
    std::copy(pending_activity_package.begin(), pending_activity_package.end(), package);
    package[pending_activity_package.size()] = L'\0';
    std::copy(pending_activity_class.begin(), pending_activity_class.end(), class_name);
    class_name[pending_activity_class.size()] = L'\0';
    pending_activity_package.clear();
    pending_activity_class.clear();
    return 1;
}

namespace bionic::vfs {

uint64_t descriptor_limit() {
    return static_cast<uint64_t>((std::numeric_limits<int>::max)()) + 1;
}

int install_socket(std::shared_ptr<Socket> socket, int flags) {
    try {
        auto file = std::make_shared<FileDescription>();
        file->kind = NodeKind::socket;
        file->flags = O_RDWR | flags;
        file->socket = std::move(socket);
        return descriptors().insert(std::move(file));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

std::shared_ptr<Socket> lookup_socket(int fd) {
    try {
        const auto file = descriptors().get(fd);
        if (!file || !file->socket) {
            fail(file ? 88 : 9);
            return {};
        }
        return file->socket;
    } catch (const std::bad_alloc&) {
        fail(12);
        return {};
    }
}

HANDLE open_ea_path(const char* path, DWORD access, bool nofollow) {
    if (!path) { fail(14); return INVALID_HANDLE_VALUE; }
    try {
        const auto routed = resolve_path(AT_FDCWD, path);
        if (!routed) return INVALID_HANDLE_VALUE;
        if (routed->kind != PathKind::disk) {
            struct stat info{};
            if (stat_path(AT_FDCWD, path, info, nofollow) == 0) fail(95);
            return INVALID_HANDLE_VALUE;
        }
        const bool directory = std::string_view(path).ends_with('/');
        DWORD flags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_POSIX_SEMANTICS;
        if (nofollow && !directory) flags |= FILE_FLAG_OPEN_REPARSE_POINT;
        HANDLE result = CreateFileW(routed->host.c_str(), access | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, flags, nullptr);
        if (result == INVALID_HANDLE_VALUE) fail(windows_error(GetLastError()));
        else if (directory) {
            FILE_BASIC_INFO info{};
            if (!GetFileInformationByHandleEx(result, FileBasicInfo, &info, sizeof(info))) {
                fail(windows_error(GetLastError()));
                CloseHandle(result);
                return INVALID_HANDLE_VALUE;
            }
            if (!(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                CloseHandle(result);
                fail(20);
                return INVALID_HANDLE_VALUE;
            }
        }
        return result;
    } catch (const std::bad_alloc&) {
        fail(12);
        return INVALID_HANDLE_VALUE;
    }
}

HANDLE open_ea_descriptor(int fd, DWORD access) {
    const auto file = descriptors().get(fd);
    if (!file || file->kind != NodeKind::handle || GetFileType(file->handle) != FILE_TYPE_DISK) {
        fail(file ? 95 : 9);
        return INVALID_HANDLE_VALUE;
    }
    const DWORD flags = FILE_FLAG_BACKUP_SEMANTICS |
        ((file->flags & O_NOFOLLOW) ? FILE_FLAG_OPEN_REPARSE_POINT : 0);
    const HANDLE result = ReOpenFile(file->handle, access,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, flags);
    if (result == INVALID_HANDLE_VALUE) fail(windows_error(GetLastError()));
    return result;
}

HANDLE duplicate_mapping_file(int fd, int& flags, uint64_t& section_size,
                               int& section_protection, uint64_t& shared_object_id,
                               uint64_t offset, uint64_t length, int protection, std::string& path) {
    try {
        shared_object_id = 0;
        const auto file = descriptors().get(fd);
        auto error = [](int number) {
            fail(number);
            return INVALID_HANDLE_VALUE;
        };
        if (!file) return error(9);
        std::lock_guard lock(file->io);
        if (file->kind == NodeKind::binder) {
            constexpr uint64_t capacity = 1024 * 1024;
            if (offset || length > capacity || protection != PROT_READ)
                return error(22);
            if (file->handle == INVALID_HANDLE_VALUE) {
                file->handle = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                                  0, static_cast<DWORD>(capacity), nullptr);
                if (!file->handle) {
                    file->handle = INVALID_HANDLE_VALUE;
                    return error(windows_error(GetLastError()));
                }
            }
            section_size = capacity;
            section_protection = PROT_READ;
            if (!file->shared_mapping_object_id)
                file->shared_mapping_object_id =
                    next_shared_mapping_object_id.fetch_add(1, std::memory_order_relaxed);
            shared_object_id = file->shared_mapping_object_id;
            path = file->guest_path;
        } else if (file->ashmem) {
            const auto& region = *file->ashmem;
            SYSTEM_INFO system{};
            GetSystemInfo(&system);
            const uint64_t mask = system.dwPageSize - 1;
            const uint64_t rounded = (region.size + mask) & ~mask;
            if (offset >= region.size || length > rounded - offset) return error(22);
            if (protection & ~region.protection) return error(13);
            path = "/dev/ashmem/";
            path.append(region.name.data());
            path.append(" (deleted)");
            if (file->handle == INVALID_HANDLE_VALUE) {
                const HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr,
                    PAGE_EXECUTE_READWRITE, static_cast<DWORD>(region.size >> 32),
                    static_cast<DWORD>(region.size), nullptr);
                if (!section) return error(windows_error(GetLastError()));
                file->handle = section;
            }
            section_size = region.size;
            section_protection = region.protection;
            shared_object_id = region.shared_object_id;
        } else if (file->directory || file->kind != NodeKind::handle ||
                   GetFileType(file->handle) != FILE_TYPE_DISK) {
            return error(19);
        } else {
            path = file->guest_path;
            if (file->memfd) section_protection = PROT_EXEC;
        }
        HANDLE duplicate = INVALID_HANDLE_VALUE;
        if (!DuplicateHandle(GetCurrentProcess(), file->handle, GetCurrentProcess(), &duplicate,
                             0, FALSE, DUPLICATE_SAME_ACCESS)) {
            fail(windows_error(GetLastError()));
            return INVALID_HANDLE_VALUE;
        }
        flags = file->flags;
        return duplicate;
    } catch (const std::bad_alloc&) {
        fail(12);
        return INVALID_HANDLE_VALUE;
    }
}

int errno_from_windows(DWORD error) {
    return windows_error(error);
}

} // namespace bionic::vfs

DIR* fdopendir(int fd) {
    try {
        const auto file = descriptors().get(fd);
        if (!file || !file->directory) {
            fail(file ? 20 : 9);
            return nullptr;
        }
        auto directory = std::make_unique<DIR>();
        directory->fd = fd;
        if (file->kind == NodeKind::virtual_directory) {
            directory->virtual_directory = virtual_directory(file->guest_path);
            if (directory->virtual_directory == drives_root) directory->drives = GetLogicalDrives();
        } else {
            if (!DuplicateHandle(GetCurrentProcess(), file->handle, GetCurrentProcess(),
                                 &directory->scan, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                directory->scan = INVALID_HANDLE_VALUE;
                fail(windows_error(GetLastError()));
                return nullptr;
            }
        }
        return directory.release();
    } catch (const std::bad_alloc&) {
        fail(12);
        return nullptr;
    }
}

DIR* opendir(const char* path) {
    const int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return nullptr;
    DIR* directory = fdopendir(fd);
    if (!directory) {
        const int error = guest_errno;
        close(fd);
        guest_errno = error;
    }
    return directory;
}

struct dirent* readdir(DIR* directory) {
    if (!directory) {
        fail(9);
        return nullptr;
    }
    std::lock_guard lock(directory->mutex);
    return next_dirent(*directory) ? &directory->entry : nullptr;
}

struct dirent64* readdir64(DIR* directory) {
    if (!directory) {
        fail(9);
        return nullptr;
    }
    std::lock_guard lock(directory->mutex);
    if (!next_dirent(*directory)) return nullptr;
    std::memcpy(&directory->entry64, &directory->entry, sizeof(directory->entry));
    return &directory->entry64;
}

int readdir_r(DIR* directory, struct dirent* entry, struct dirent** result) {
    return read_dirent_copy(directory, entry, result);
}

int readdir64_r(DIR* directory, struct dirent64* entry, struct dirent64** result) {
    return read_dirent_copy(directory, entry, result);
}

int dirfd(DIR* directory) {
    return directory ? directory->fd : fail(9);
}

void rewinddir(DIR* directory) {
    if (!directory) return;
    std::lock_guard lock(directory->mutex);
    reset_dirent(*directory);
}

int64_t telldir(DIR* directory) {
    if (!directory) return fail(9);
    std::lock_guard lock(directory->mutex);
    return directory->index;
}

void seekdir(DIR* directory, int64_t location) {
    if (!directory || location < 0) {
        fail(directory ? 22 : 9);
        return;
    }
    std::lock_guard lock(directory->mutex);
    if (directory->index == location) return;
    if (directory->index > location) reset_dirent(*directory);
    while (directory->index < location && next_dirent(*directory)) {
    }
}

int closedir(DIR* directory) {
    if (!directory) return fail(9);
    const int fd = directory->fd;
    delete directory;
    return close(fd);
}

int fstat(int fd, struct stat* result) {
    if (!result) return fail(14);
    try {
        struct stat metadata{};
        const int status = stat_descriptor(fd, metadata);
        if (status == 0) *result = metadata;
        return status;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int fstatat(int dirfd, const char* path, struct stat* result, int flags) {
    if (!result) return fail(14);
    try {
        struct stat metadata{};
        const int status = stat_path(dirfd, path, metadata, flags);
        if (status == 0) *result = metadata;
        return status;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int statx(int dirfd, const char* path, int flags, unsigned mask, struct statx* result) {
    static_assert(sizeof(struct statx) == 256 && offsetof(struct statx, stx_atime) == 64);
    constexpr int no_automount = 0x800, force_sync = 0x2000, dont_sync = 0x4000;
    constexpr int lookup_flags = AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH;
    constexpr int sync_flags = force_sync | dont_sync;
    if (!result) return fail(14);
    if ((flags & ~(lookup_flags | no_automount | sync_flags)) ||
        (flags & sync_flags) == sync_flags || (mask & STATX__RESERVED)) return fail(22);
    struct stat source{};
    if (fstatat(dirfd, path, &source, flags & lookup_flags) < 0) return -1;
    const auto timestamp = [](const bionic_timespec& time) {
        return statx_timestamp{time.tv_sec, static_cast<uint32_t>(time.tv_nsec), 0};
    };
    const auto major = [](uint64_t device) {
        return static_cast<uint32_t>(((device >> 8) & 0xfff) | ((device >> 32) & 0xfffff000));
    };
    const auto minor = [](uint64_t device) {
        return static_cast<uint32_t>((device & 0xff) | ((device >> 12) & 0xffffff00));
    };
    struct statx converted{};
    converted.stx_mask = STATX_BASIC_STATS;
    converted.stx_blksize = static_cast<uint32_t>(source.st_blksize);
    converted.stx_nlink = static_cast<uint32_t>(source.st_nlink);
    converted.stx_uid = source.st_uid;
    converted.stx_gid = source.st_gid;
    converted.stx_mode = static_cast<uint16_t>(source.st_mode);
    converted.stx_ino = source.st_ino;
    converted.stx_size = static_cast<uint64_t>(source.st_size);
    converted.stx_blocks = static_cast<uint64_t>(source.st_blocks);
    converted.stx_atime = timestamp(source.st_atim);
    converted.stx_ctime = timestamp(source.st_ctim);
    converted.stx_mtime = timestamp(source.st_mtim);
    converted.stx_rdev_major = major(source.st_rdev);
    converted.stx_rdev_minor = minor(source.st_rdev);
    converted.stx_dev_major = major(source.st_dev);
    converted.stx_dev_minor = minor(source.st_dev);
    *result = converted;
    return 0;
}

int stat(const char* path, struct stat* result) {
    return fstatat(AT_FDCWD, path, result, 0);
}

int lstat(const char* path, struct stat* result) {
    return fstatat(AT_FDCWD, path, result, AT_SYMLINK_NOFOLLOW);
}

int fstat64(int fd, struct stat64* result) {
    if (!result) return fail(14);
    struct stat metadata;
    const int status = fstat(fd, &metadata);
    if (status == 0) std::memcpy(result, &metadata, sizeof(metadata));
    return status;
}

int fstatat64(int dirfd, const char* path, struct stat64* result, int flags) {
    if (!result) return fail(14);
    struct stat metadata;
    const int status = fstatat(dirfd, path, &metadata, flags);
    if (status == 0) std::memcpy(result, &metadata, sizeof(metadata));
    return status;
}

int stat64(const char* path, struct stat64* result) {
    return fstatat64(AT_FDCWD, path, result, 0);
}

int lstat64(const char* path, struct stat64* result) {
    return fstatat64(AT_FDCWD, path, result, AT_SYMLINK_NOFOLLOW);
}

static void virtual_volume(bionic::vfs::Volume& volume, uint64_t type) {
    volume.type = type;
    volume.info.f_bsize = volume.info.f_frsize = 4096;
    volume.info.f_namemax = 255;
    volume.info.f_flag = ST_NOSUID;
}

int bionic::vfs::volume_for_fd(int fd, Volume& volume) {
    try {
        const auto file = descriptors().get(fd);
        if (!file) return fail(9);
        const auto native_type = file->kind == NodeKind::handle ? GetFileType(file->handle) : 0;
        if (native_type == FILE_TYPE_DISK) {
            const int error = query_volume(file->handle, volume);
            return error ? fail(error) : 0;
        }
        uint64_t type = TMPFS_MAGIC;
        if (file->kind == NodeKind::pipe || native_type == FILE_TYPE_PIPE) type = PIPEFS_MAGIC;
        else if (file->kind == NodeKind::socket) type = SOCKFS_MAGIC;
        else if (file->kind == NodeKind::epoll || file->kind == NodeKind::event) {
            type = ANON_INODE_FS_MAGIC;
        } else if (file->guest_path == "/proc" || file->guest_path.starts_with("/proc/")) {
            type = PROC_SUPER_MAGIC;
        }
        virtual_volume(volume, type);
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int bionic::vfs::volume_for_path(const char* path, Volume& volume) {
    if (!path) return fail(14);
    if (*path == '\0') return fail(2);
    try {
        const auto routed = resolve_path(AT_FDCWD, path);
        if (!routed) return -1;
        if (routed->kind == bionic::vfs::PathKind::proc) {
            if (const auto target = bionic::vfs::proc_executable(routed->guest)) {
                if (std::string_view(path).ends_with('/')) return fail(20);
                return volume_for_path(target->c_str(), volume);
            }
        }
        if (routed->kind == bionic::vfs::PathKind::disk) {
            FileDescription file;
            file.handle = CreateFileW(routed->host.c_str(), FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_POSIX_SEMANTICS, nullptr);
            if (file.handle == INVALID_HANDLE_VALUE) return fail(windows_error(GetLastError()));
            if (std::string_view(path).ends_with('/')) {
                FILE_BASIC_INFO attributes{};
                if (!GetFileInformationByHandleEx(file.handle, FileBasicInfo, &attributes,
                                                  sizeof(attributes))) {
                    return fail(windows_error(GetLastError()));
                }
                if (!(attributes.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return fail(20);
            }
            if (const int error = query_volume(file.handle, volume)) return fail(error);
        } else {
            struct stat metadata{};
            if (stat_path(AT_FDCWD, path, metadata, 0)) return -1;
            virtual_volume(volume, routed->kind == PathKind::proc ? PROC_SUPER_MAGIC : TMPFS_MAGIC);
        }
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int faccessat(int dirfd, const char* path, int mode, int flags) {
    try {
        return access_path(dirfd, path, mode, flags);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int access(const char* path, int mode) {
    return faccessat(AT_FDCWD, path, mode, 0);
}

int mkdirat(int dirfd, const char* path, uint32_t) {
    try {
        const auto routed = resolve_disk_mutation(dirfd, path);
        if (!routed) return -1;
        if (CreateDirectoryW(routed->host.c_str(), nullptr)) return 0;
        return fail(windows_error(GetLastError()));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int mkdir(const char* path, uint32_t mode) {
    return mkdirat(AT_FDCWD, path, mode);
}

static int set_disk_write_mode(HANDLE handle, uint32_t mode) {
    FILE_BASIC_INFO info{};
    if (!GetFileInformationByHandleEx(handle, FileBasicInfo, &info, sizeof(info))) {
        return fail(windows_error(GetLastError()));
    }
    if (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) return fail(95);
    const DWORD original = info.FileAttributes;
    DWORD attributes = original & ~(FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_NORMAL);
    if (!(mode & 0222)) attributes |= FILE_ATTRIBUTE_READONLY;
    if (attributes == 0) attributes = FILE_ATTRIBUTE_NORMAL;
    if (attributes == original) return 0;
    FILE_BASIC_INFO updated{};
    updated.FileAttributes = attributes;
    if (SetFileInformationByHandle(handle, FileBasicInfo, &updated, sizeof(updated))) return 0;
    return fail(windows_error(GetLastError()));
}

uint32_t umask(uint32_t mode) {
    return creation_mask.exchange(mode & 0777, std::memory_order_relaxed);
}

int mount(const char* source, const char* target, const char*, uint64_t flags, const void*) {
    if (!target || (flags == MS_BIND && !source)) return fail(14);
    if (flags != MS_BIND) return fail(95);
    try {
        const auto from = resolve_disk_mutation(AT_FDCWD, source);
        const auto to = resolve_disk_mutation(AT_FDCWD, target);
        if (!from || !to) return -1;
        struct stat metadata{};
        if (lstat(source, &metadata) < 0) return -1;
        if (!S_ISDIR(metadata.st_mode)) return fail(20);
        if (lstat(target, &metadata) < 0) return -1;
        if (!S_ISDIR(metadata.st_mode)) return fail(20);
        std::lock_guard lock(bind_mount_mutex);
        if (!bind_mounts.try_emplace(to->guest, from->host).second) return fail(16);
        bionic::vfs::publish_mount_snapshot(mounts(), bind_mounts);
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int umount2(const char* target, int flags) {
    if (!target) return fail(14);
    if (flags != MNT_DETACH) return fail(95);
    try {
        const auto path = resolve_disk_mutation(AT_FDCWD, target);
        if (!path) return -1;
        std::lock_guard lock(bind_mount_mutex);
        if (!bind_mounts.erase(path->guest)) return fail(22);
        bionic::vfs::publish_mount_snapshot(mounts(), bind_mounts);
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int mknodat(int dirfd, const char* path, uint32_t mode, uint64_t) {
    if (!path) return fail(14);
    const auto type = mode & S_IFMT;
    if (type != 0 && type != S_IFREG) return fail(95);
    try {
        const auto routed = resolve_disk_mutation(dirfd, path);
        if (!routed) return -1;
        if (std::string_view(path).ends_with('/')) return fail(2);
        FileDescription file;
        const DWORD attributes = creation_attributes(mode);
        file.handle = CreateFileW(routed->host.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
            attributes | FILE_FLAG_POSIX_SEMANTICS, nullptr);
        if (file.handle == INVALID_HANDLE_VALUE) return fail(windows_error(GetLastError()));
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int mknod(const char* path, uint32_t mode, uint64_t device) {
    return mknodat(AT_FDCWD, path, mode, device);
}

int fchmod(int fd, uint32_t mode) {
    const auto file = descriptors().get(fd);
    if (!file) return fail(9);
    if (file->kind != NodeKind::handle || GetFileType(file->handle) != FILE_TYPE_DISK) return fail(95);
    FileDescription attributes;
    attributes.handle = ReOpenFile(file->handle, FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_FLAG_BACKUP_SEMANTICS);
    if (attributes.handle == INVALID_HANDLE_VALUE) return fail(windows_error(GetLastError()));
    return set_disk_write_mode(attributes.handle, mode);
}

static int check_ownership(const struct stat& info, uint32_t user, uint32_t group) {
    if ((user != UINT32_MAX && user != info.st_uid) ||
        (group != UINT32_MAX && group != info.st_gid)) return fail(1);
    return 0;
}

int fchown(int fd, uint32_t user, uint32_t group) {
    struct stat info{};
    return fstat(fd, &info) == 0 ? check_ownership(info, user, group) : -1;
}

int chown(const char* path, uint32_t user, uint32_t group) {
    struct stat info{};
    return stat(path, &info) == 0 ? check_ownership(info, user, group) : -1;
}

int lchown(const char* path, uint32_t user, uint32_t group) {
    struct stat info{};
    return lstat(path, &info) == 0 ? check_ownership(info, user, group) : -1;
}

int fchmodat(int dirfd, const char* path, uint32_t mode, int flags) {
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) return fail(22);
    if (!path) return fail(14);
    if (!*path && (flags & AT_EMPTY_PATH)) {
        if (dirfd != AT_FDCWD) return fchmod(dirfd, mode);
        path = ".";
    }
    try {
        const auto routed = resolve_disk_mutation(dirfd, path);
        if (!routed) return -1;
        FileDescription file;
        DWORD attributes = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_POSIX_SEMANTICS;
        const bool trailing_slash = std::string_view(path).ends_with('/');
        if ((flags & AT_SYMLINK_NOFOLLOW) && !trailing_slash) attributes |= FILE_FLAG_OPEN_REPARSE_POINT;
        file.handle = CreateFileW(routed->host.c_str(), FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            attributes, nullptr);
        if (file.handle == INVALID_HANDLE_VALUE) return fail(windows_error(GetLastError()));
        struct stat info{};
        if (stat_handle(file.handle, info) != 0) return -1;
        if (trailing_slash && !S_ISDIR(info.st_mode)) return fail(20);
        if (S_ISLNK(info.st_mode)) return fail(95);
        return set_disk_write_mode(file.handle, mode);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int chmod(const char* path, uint32_t mode) {
    return fchmodat(AT_FDCWD, path, mode, 0);
}

int futimens(int fd, const bionic_timespec times[2]) {
    FileTimes timestamps;
    if (timestamps.load(times)) return -1;
    try {
        const auto file = descriptors().get(fd);
        if (!file) return fail(9);
        if (timestamps.omit[0] && timestamps.omit[1]) return 0;
        if (file->kind != NodeKind::handle || GetFileType(file->handle) != FILE_TYPE_DISK) {
            return fail(30);
        }
        if (timestamps.apply(file->handle)) return 0;
        const DWORD error = GetLastError();
        if (error != ERROR_ACCESS_DENIED) return fail(windows_error(error));
        FileDescription attributes;
        attributes.handle = ReOpenFile(file->handle, FILE_WRITE_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_FLAG_BACKUP_SEMANTICS);
        if (attributes.handle == INVALID_HANDLE_VALUE) return fail(windows_error(GetLastError()));
        return timestamps.apply(attributes.handle) ? 0 : fail(windows_error(GetLastError()));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int utimensat(int dirfd, const char* path, const bionic_timespec times[2], int flags) {
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) return fail(22);
    if (!path || ((*path == '\0') && (flags & AT_EMPTY_PATH) && dirfd != AT_FDCWD)) {
        return futimens(dirfd, times);
    }
    if (*path == '\0' && (flags & AT_EMPTY_PATH)) {
        return utimensat(AT_FDCWD, ".", times, flags & ~AT_EMPTY_PATH);
    }
    FileTimes timestamps;
    if (timestamps.load(times)) return -1;
    try {
        if (timestamps.omit[0] && timestamps.omit[1]) return 0;
        const auto routed = resolve_disk_mutation(dirfd, path);
        if (!routed) return -1;
        const bool trailing_slash = std::string_view(path).ends_with('/');
        DWORD attributes = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_POSIX_SEMANTICS;
        if ((flags & AT_SYMLINK_NOFOLLOW) && !trailing_slash) attributes |= FILE_FLAG_OPEN_REPARSE_POINT;
        FileDescription file;
        file.handle = CreateFileW(routed->host.c_str(), FILE_WRITE_ATTRIBUTES | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            attributes, nullptr);
        if (file.handle == INVALID_HANDLE_VALUE) return fail(windows_error(GetLastError()));
        if (trailing_slash) {
            FILE_BASIC_INFO info{};
            if (!GetFileInformationByHandleEx(file.handle, FileBasicInfo, &info, sizeof(info))) {
                return fail(windows_error(GetLastError()));
            }
            if (!(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return fail(20);
        }
        return timestamps.apply(file.handle) ? 0 : fail(windows_error(GetLastError()));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int utimes(const char* path, const bionic_timeval times[2]) {
    if (!path) return fail(14);
    if (!times) return utimensat(AT_FDCWD, path, nullptr, 0);
    bionic_timespec converted[2]{};
    for (size_t i = 0; i < 2; ++i) {
        if (times[i].tv_usec < 0 || times[i].tv_usec >= 1000000) return fail(22);
        converted[i] = {times[i].tv_sec, times[i].tv_usec * 1000};
    }
    return utimensat(AT_FDCWD, path, converted, 0);
}

int unlinkat(int dirfd, const char* path, int flags) {
    if (flags & ~AT_REMOVEDIR) return fail(22);
    try {
        const auto routed = resolve_disk_mutation(dirfd, path);
        if (!routed) return -1;
        FileDescription file;
        file.handle = CreateFileW(routed->host.c_str(), DELETE | FILE_READ_ATTRIBUTES,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS |
                                  FILE_FLAG_POSIX_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file.handle == INVALID_HANDLE_VALUE) return fail(windows_error(GetLastError()));
        struct stat info{};
        if (stat_handle(file.handle, info) != 0) return -1;
        if (flags & AT_REMOVEDIR) {
            if (!S_ISDIR(info.st_mode)) return fail(20);
        } else if (S_ISDIR(info.st_mode)) {
            return fail(21);
        } else if (std::string_view(path).ends_with('/')) {
            return fail(20);
        }
        FILE_DISPOSITION_INFO_EX disposition{
            FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS |
            FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE
        };
        if (SetFileInformationByHandle(file.handle, FileDispositionInfoEx, &disposition,
                                      sizeof(disposition))) return 0;
        return fail(windows_error(GetLastError()));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int unlink(const char* path) {
    return unlinkat(AT_FDCWD, path, 0);
}

int linkat(int source_fd, const char* source, int destination_fd,
           const char* destination, int flags) {
    if (flags & ~AT_SYMLINK_FOLLOW) return fail(22);
    try {
        auto from = resolve_disk_mutation(source_fd, source);
        if (!from) return -1;
        const auto to = resolve_disk_mutation(destination_fd, destination);
        if (!to) return -1;
        struct stat metadata{};
        if (stat_path(source_fd, source, metadata, (flags & AT_SYMLINK_FOLLOW) ? 0 : AT_SYMLINK_NOFOLLOW))
            return -1;
        if (S_ISDIR(metadata.st_mode)) return fail(1);
        if (std::string_view(destination).ends_with('/')) return fail(2);
        if (flags & AT_SYMLINK_FOLLOW) {
            char canonical[4096];
            if (!realpath(from->guest.c_str(), canonical)) return -1;
            from = resolve_disk_mutation(AT_FDCWD, canonical);
            if (!from) return -1;
        }
        if (S_ISLNK(metadata.st_mode)) return fail(95);
        return CreateHardLinkW(to->host.c_str(), from->host.c_str(), nullptr)
            ? 0 : fail(windows_error(GetLastError()));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int link(const char* source, const char* destination) {
    return linkat(AT_FDCWD, source, AT_FDCWD, destination, 0);
}

int symlinkat(const char* target, int dirfd, const char* path) {
    if (!target) return fail(14);
    if (!*target) return fail(2);
    try {
        const auto destination = resolve_disk_mutation(dirfd, path);
        if (!destination) return -1;
        if (std::string_view(path).ends_with('/')) return fail(2);
        const std::string_view name(target);
        std::wstring host_target;
        std::wstring probe_path;
        if (name.starts_with('/')) {
            const auto routed = resolve_disk_mutation(AT_FDCWD, target);
            if (!routed) return -1;
            probe_path = host_target = routed->host;
        } else {
            if (name.size() > INT_MAX || name.find_first_of("\\:") != name.npos) return fail(22);
            const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, target, -1, nullptr, 0);
            if (!size) return fail(84);
            host_target.resize(size);
            if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, target, -1, host_target.data(), size))
                return fail(84);
            host_target.pop_back();
            std::ranges::replace(host_target, L'/', L'\\');
            probe_path = destination->host.substr(0, destination->host.find_last_of(L'\\') + 1) + host_target;
        }
        const DWORD attributes = GetFileAttributesW(probe_path.c_str());
        DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
        if (name.ends_with('/') || (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)))
            flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
        if (CreateSymbolicLinkW(destination->host.c_str(), host_target.c_str(), flags)) return 0;
        const DWORD error = GetLastError();
        return fail(error == ERROR_PRIVILEGE_NOT_HELD ? 1 : windows_error(error));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int symlink(const char* target, const char* path) {
    return symlinkat(target, AT_FDCWD, path);
}

int flock(int fd, int operation) {
    const int kind = operation & ~LOCK_NB;
    if (kind != LOCK_EX && kind != LOCK_SH && kind != LOCK_UN) return fail(22);
    try {
        const auto file = descriptors().get(fd);
        if (!file) return fail(9);
        if (file->kind != NodeKind::handle || GetFileType(file->handle) != FILE_TYPE_DISK)
            return fail(95);
        std::lock_guard lock(file->flock_mutex);
        if (file->flock_kind == kind || (kind == LOCK_UN && !file->flock_kind)) return 0;
        OVERLAPPED range{};
        if (file->flock_kind) {
            if (!UnlockFileEx(file->handle, 0, MAXDWORD, MAXDWORD, &range))
                return fail(windows_error(GetLastError()));
            file->flock_kind = 0;
        }
        if (kind == LOCK_UN) return 0;
        DWORD flags = kind == LOCK_EX ? LOCKFILE_EXCLUSIVE_LOCK : 0;
        if (operation & LOCK_NB) flags |= LOCKFILE_FAIL_IMMEDIATELY;
        if (!LockFileEx(file->handle, flags, 0, MAXDWORD, MAXDWORD, &range)) {
            const DWORD error = GetLastError();
            if (error == ERROR_IO_PENDING) {
                DWORD transferred;
                if (!GetOverlappedResult(file->handle, &range, &transferred, TRUE))
                    return fail(windows_error(GetLastError()));
            } else {
                return fail(error == ERROR_LOCK_VIOLATION ? 11 : windows_error(error));
            }
        }
        file->flock_kind = kind;
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int bionic_remove(const char* path) {
    const int result = unlink(path);
    return result < 0 && guest_errno == 21 ? rmdir(path) : result;
}

char* realpath(const char* path, char* resolved) {
    try {
        struct stat metadata{};
        if (stat_path(AT_FDCWD, path, metadata, 0) != 0) return nullptr;
        auto routed = resolve_path(AT_FDCWD, path);
        if (!routed) return nullptr;
        auto result = routed->guest;
        if (auto executable = bionic::vfs::proc_executable(result)) {
            result = std::move(*executable);
        } else if (routed->kind == bionic::vfs::PathKind::disk) {
            FileDescription file;
            file.handle = CreateFileW(routed->host.c_str(), FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_POSIX_SEMANTICS, nullptr);
            if (file.handle == INVALID_HANDLE_VALUE) {
                fail(windows_error(GetLastError()));
                return nullptr;
            }
            const DWORD required = GetFinalPathNameByHandleW(file.handle, nullptr, 0, 0);
            if (!required) {
                fail(windows_error(GetLastError()));
                return nullptr;
            }
            std::wstring final_path(required, L'\0');
            const DWORD length = GetFinalPathNameByHandleW(file.handle, final_path.data(), required, 0);
            if (!length || length >= required) {
                fail(length >= required ? 36 : windows_error(GetLastError()));
                return nullptr;
            }
            final_path.resize(length);
            if (auto guest = bionic::vfs::canonical_guest_path(
                    mounts(), routed->guest, final_path)) {
                result = std::move(*guest);
            } else if (CompareStringOrdinal(final_path.c_str(), -1,
                                            routed->host.c_str(), -1, TRUE) != CSTR_EQUAL) {
                if (!final_path.starts_with(LR"(\\?\)") || final_path.size() < 7 ||
                    final_path[5] != L':' || final_path[6] != L'\\') {
                    fail(95);
                    return nullptr;
                }
                const auto* tail = final_path.c_str() + 6;
                const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, tail, -1,
                    nullptr, 0, nullptr, nullptr);
                if (!size) {
                    fail(84);
                    return nullptr;
                }
                std::string guest_tail(size, '\0');
                if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, tail, -1,
                        guest_tail.data(), size, nullptr, nullptr)) {
                    fail(84);
                    return nullptr;
                }
                guest_tail.pop_back();
                std::ranges::replace(guest_tail, '\\', '/');
                result = "/mnt/" + std::string(1, static_cast<char>(final_path[4])) + guest_tail;
            }
        }
        if (result.size() >= 4096) {
            fail(36);
            return nullptr;
        }
        if (!resolved) resolved = static_cast<char*>(bionic_malloc(result.size() + 1));
        if (resolved) std::memcpy(resolved, result.c_str(), result.size() + 1);
        return resolved;
    } catch (const std::bad_alloc&) {
        fail(12);
        return nullptr;
    }
}

int rmdir(const char* path) {
    return unlinkat(AT_FDCWD, path, AT_REMOVEDIR);
}

int renameat2(int old_dirfd, const char* old_path, int new_dirfd,
              const char* new_path, unsigned flags) {
    constexpr unsigned known_flags = RENAME_NOREPLACE | RENAME_EXCHANGE | RENAME_WHITEOUT;
    if ((flags & ~known_flags) || ((flags & RENAME_EXCHANGE) && flags != RENAME_EXCHANGE))
        return fail(22);
    if (flags & (RENAME_EXCHANGE | RENAME_WHITEOUT)) return fail(95);
    try {
        const auto source = resolve_disk_mutation(old_dirfd, old_path);
        if (!source) return -1;
        const auto destination = resolve_disk_mutation(new_dirfd, new_path);
        if (!destination) return -1;
        if (std::string_view(old_path).ends_with('/') || std::string_view(new_path).ends_with('/')) {
            struct stat info{};
            if (stat_path(old_dirfd, old_path, info, 0) != 0) return -1;
            if (!S_ISDIR(info.st_mode)) return fail(20);
        }
        FileDescription file;
        file.handle = CreateFileW(source->host.c_str(), DELETE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS |
                                  FILE_FLAG_POSIX_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file.handle == INVALID_HANDLE_VALUE) return fail(windows_error(GetLastError()));
        if (destination->host.size() >= 32768) return fail(36);
        const auto name_bytes = static_cast<DWORD>(destination->host.size() * sizeof(wchar_t));
        const auto size = static_cast<DWORD>(sizeof(FILE_RENAME_INFO) + name_bytes);
        auto storage = std::make_unique<unsigned char[]>(size);
        auto* info = reinterpret_cast<FILE_RENAME_INFO*>(storage.get());
        info->Flags = FILE_RENAME_FLAG_POSIX_SEMANTICS;
        if (!(flags & RENAME_NOREPLACE)) info->Flags |= FILE_RENAME_FLAG_REPLACE_IF_EXISTS;
        info->FileNameLength = name_bytes;
        std::memcpy(storage.get() + offsetof(FILE_RENAME_INFO, FileName),
                    destination->host.c_str(), name_bytes);
        if (SetFileInformationByHandle(file.handle, FileRenameInfoEx, info, size)) return 0;
        return fail(windows_error(GetLastError()));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int renameat(int old_dirfd, const char* old_path, int new_dirfd, const char* new_path) {
    return renameat2(old_dirfd, old_path, new_dirfd, new_path, 0);
}

int bionic_rename(const char* old_path, const char* new_path) {
    return renameat(AT_FDCWD, old_path, AT_FDCWD, new_path);
}

int creat(const char* path, uint32_t mode) {
    return open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
}

int creat64(const char* path, uint32_t mode) {
    return creat(path, mode);
}

extern "C" BIONIC_CALL int bionic_openat_impl(int dirfd, const char* path, int flags, uint32_t mode) {
    try {
        return open_path(dirfd, path, flags, mode);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

static_assert(AT_FDCWD == -100);
// The optional SysV mode argument arrives in a general-purpose register.
__asm__(R"(
    .att_syntax
    .text
    .globl open, open64, openat, openat64
open:
open64:
    movl %edx, %ecx
    movl %esi, %edx
    movq %rdi, %rsi
    movl $-100, %edi
openat:
openat64:
    jmp bionic_openat_impl
    .intel_syntax noprefix
)");

int pipe2(int fds[2], int flags) {
    if (!fds) return fail(14);
    if (flags & ~(O_CLOEXEC | O_NONBLOCK)) return fail(22);
    try {
        auto pipe = std::make_shared<Pipe>();
        pipe->inode = next_pipe_inode.fetch_add(1, std::memory_order_relaxed);
        auto reader = std::make_shared<FileDescription>();
        auto writer = std::make_shared<FileDescription>();
        reader->kind = writer->kind = NodeKind::pipe;
        reader->flags = O_RDONLY | flags;
        writer->flags = O_WRONLY | flags;
        reader->pipe = writer->pipe = std::move(pipe);
        return descriptors().insert_pair(reader, writer, fds);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int pipe(int fds[2]) {
    return pipe2(fds, 0);
}

int inotify_init1(int flags) {
    if (flags & ~(IN_NONBLOCK | IN_CLOEXEC)) return fail(22);
    try {
        auto file = std::make_shared<FileDescription>();
        file->kind = NodeKind::inotify;
        file->flags = O_RDONLY | flags;
        file->inotify = std::make_unique<Inotify>();
        return descriptors().insert(std::move(file));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int inotify_init() { return inotify_init1(0); }

int inotify_add_watch(int fd, const char* path, uint32_t mask) {
    constexpr uint32_t supported = IN_CREATE | IN_DELETE | IN_MODIFY | IN_ATTRIB |
                                   IN_MOVED_FROM | IN_MOVED_TO;
    constexpr uint32_t options = IN_ONLYDIR | IN_DONT_FOLLOW | IN_MASK_ADD | IN_MASK_CREATE;
    if (!path) return fail(14);
    if (!(mask & supported) || (mask & ~(supported | options)) ||
        ((mask & IN_MASK_ADD) && (mask & IN_MASK_CREATE))) return fail(22);
    try {
        const auto file = descriptors().get(fd);
        if (!file || !file->inotify) return fail(file ? 22 : 9);
        const auto target = resolve_path(AT_FDCWD, path);
        if (!target) return -1;
        if (target->kind != bionic::vfs::PathKind::disk) return fail(95);
        auto& state = *file->inotify;
        std::lock_guard lock(state.mutex);
        collect_watch_events(state);
        for (const auto& [wd, existing] : state.watches) {
            if (existing->path != target->host) continue;
            if (mask & IN_MASK_CREATE) return fail(17);
            existing->mask = (mask & supported) | (mask & IN_MASK_ADD ? existing->mask : 0);
            return wd;
        }
        auto watch = std::make_unique<DirectoryWatch>();
        constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
        const DWORD attributes = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED |
            ((mask & IN_DONT_FOLLOW) ? FILE_FLAG_OPEN_REPARSE_POINT : 0);
        watch->directory = CreateFileW(target->host.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
                                       share, nullptr, OPEN_EXISTING, attributes, nullptr);
        if (watch->directory == INVALID_HANDLE_VALUE) return fail(windows_error(GetLastError()));
        FILE_ATTRIBUTE_TAG_INFO info{};
        if (!GetFileInformationByHandleEx(watch->directory, FileAttributeTagInfo, &info, sizeof(info)))
            return fail(windows_error(GetLastError()));
        if (!(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return fail(mask & IN_ONLYDIR ? 20 : 95);
        if ((mask & IN_DONT_FOLLOW) && info.ReparseTag) return fail(95);
        watch->io.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!watch->io.hEvent) return fail(windows_error(GetLastError()));
        watch->path = target->host;
        watch->mask = mask & supported;
        if (!watch->start()) return fail(windows_error(GetLastError()));
        if (state.next_watch == INT_MAX) return fail(28);
        const int wd = state.next_watch++;
        state.watches.emplace(wd, std::move(watch));
        state.changed.notify_all();
        notify_poll();
        return wd;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int inotify_rm_watch(int fd, int wd) {
    const auto file = descriptors().get(fd);
    if (!file || !file->inotify) return fail(file ? 22 : 9);
    auto& state = *file->inotify;
    try {
        std::lock_guard lock(state.mutex);
        collect_watch_events(state);
        const auto watch = state.watches.find(wd);
        if (watch == state.watches.end()) return fail(22);
        enqueue_watch_event(state, wd, IN_IGNORED, 0);
        state.watches.erase(watch);
        state.changed.notify_all();
        notify_poll();
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int timerfd_create(int clock, int flags) {
    if ((clock != CLOCK_MONOTONIC && clock != CLOCK_REALTIME) ||
        (flags & ~(TFD_NONBLOCK | TFD_CLOEXEC))) return fail(22);
    try {
        auto file = std::make_shared<FileDescription>();
        file->kind = NodeKind::timer;
        file->flags = O_RDONLY | flags;
        file->timer = std::make_unique<Timer>();
        file->timer->clock = clock;
        return descriptors().insert(std::move(file));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int timerfd_settime(int fd, int flags, const bionic_itimerspec* value, bionic_itimerspec* previous) {
    if (flags & ~(TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET)) return fail(22);
    if (flags & TFD_TIMER_CANCEL_ON_SET) return fail(95);
    if (!value) return fail(14);
    int64_t interval, deadline;
    if (!timer_nanoseconds(value->it_interval, interval) ||
        !timer_nanoseconds(value->it_value, deadline)) return fail(22);
    const auto file = descriptors().get(fd);
    if (!file || !file->timer) return fail(file ? 22 : 9);
    auto& timer = *file->timer;
    {
        std::lock_guard lock(timer.mutex);
        const int clock = flags & TFD_TIMER_ABSTIME ? timer.clock : CLOCK_MONOTONIC;
        const auto now = timer_now(clock);
        const auto old_now = timer_now(timer.deadline_clock);
        if (now < 0 || old_now < 0) return fail(75);
        if (deadline && !(flags & TFD_TIMER_ABSTIME)) {
            if (deadline > INT64_MAX - now) return fail(75);
            deadline += now;
        }
        if (previous) *previous = timer_snapshot(timer, old_now);
        timer.deadline_clock = clock;
        timer.deadline = deadline;
        timer.interval = interval;
    }
    timer.changed.notify_all();
    notify_poll();
    return 0;
}

int timerfd_gettime(int fd, bionic_itimerspec* value) {
    if (!value) return fail(14);
    const auto file = descriptors().get(fd);
    if (!file || !file->timer) return fail(file ? 22 : 9);
    const auto& timer = *file->timer;
    std::lock_guard lock(file->timer->mutex);
    const auto now = timer_now(timer.deadline_clock);
    if (now < 0) return fail(75);
    *value = timer_snapshot(timer, now);
    return 0;
}

int eventfd(unsigned int initial_value, int flags) {
    if (flags & ~(EFD_SEMAPHORE | EFD_NONBLOCK | EFD_CLOEXEC)) return fail(22);
    try {
        auto file = std::make_shared<FileDescription>();
        file->kind = NodeKind::event;
        file->flags = O_RDWR | (flags & (EFD_NONBLOCK | EFD_CLOEXEC));
        file->event = std::make_unique<EventCounter>();
        file->event->count = initial_value;
        file->event->semaphore = (flags & EFD_SEMAPHORE) != 0;
        return descriptors().insert(std::move(file));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int eventfd_read(int fd, eventfd_t* value) {
    return read(fd, value, sizeof(*value)) == sizeof(*value) ? 0 : -1;
}

int eventfd_write(int fd, eventfd_t value) {
    return write(fd, &value, sizeof(value)) == sizeof(value) ? 0 : -1;
}

int epoll_create1(int flags) {
    if (flags & ~EPOLL_CLOEXEC) return fail(22);
    try {
        auto file = std::make_shared<FileDescription>();
        file->kind = NodeKind::epoll;
        file->flags = O_RDWR | flags;
        file->epoll = std::make_unique<Epoll>();
        return descriptors().insert(std::move(file));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int epoll_create(int size) {
    return size > 0 ? epoll_create1(0) : fail(22);
}

int epoll_ctl(int epoll_fd, int operation, int fd, epoll_event* event) {
    if (operation != EPOLL_CTL_ADD && operation != EPOLL_CTL_MOD && operation != EPOLL_CTL_DEL) {
        return fail(22);
    }
    if (operation != EPOLL_CTL_DEL &&
        (!event || (event->events & (EPOLLET | EPOLLEXCLUSIVE)))) {
        return fail(event ? 95 : 14);
    }
    try {
        const auto poller = descriptors().get(epoll_fd);
        const auto target = descriptors().get(fd);
        if (!poller || !target) return fail(9);
        if (!poller->epoll || poller == target) return fail(22);
        if (target->epoll) return fail(95);
        const bool native_pipe = target->kind == NodeKind::handle &&
                                 GetFileType(target->handle) == FILE_TYPE_PIPE;
        if (!target->pipe && !target->event && !target->socket && !native_pipe) return fail(1);
        auto& state = *poller->epoll;
        {
            std::lock_guard lock(state.mutex);
            std::erase_if(state.registered, [](const EpollRegistration& entry) {
                return entry.file.expired();
            });
            const auto entry = std::find_if(state.registered.begin(), state.registered.end(),
                [&](const EpollRegistration& item) { return item.fd == fd && item.file.lock() == target; });
            if (operation == EPOLL_CTL_ADD) {
                if (entry != state.registered.end()) return fail(17);
                state.registered.push_back({fd, target, *event});
            } else {
                if (entry == state.registered.end()) return fail(2);
                if (operation == EPOLL_CTL_MOD) {
                    entry->event = *event;
                    entry->enabled = true;
                } else {
                    state.registered.erase(entry);
                }
            }
        }
        notify_poll();
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int epoll_wait(int epoll_fd, epoll_event* events, int count, int timeout) {
    if (count <= 0 || count > INT_MAX / static_cast<int>(sizeof(epoll_event))) return fail(22);
    if (!events) return fail(14);
    try {
        const auto poller = descriptors().get(epoll_fd);
        if (!poller) return fail(9);
        if (!poller->epoll) return fail(22);
        auto& state = *poller->epoll;
        const auto started = GetTickCount64();
        for (;;) {
            auto revision = std::atomic_ref(poll_revision).load(std::memory_order_acquire);
            bool native_wait = false;
            int ready = 0;
            {
                std::lock_guard lock(state.mutex);
                std::erase_if(state.registered, [](const EpollRegistration& entry) {
                    return entry.file.expired();
                });
                const auto total = state.registered.size();
                for (size_t checked = 0; checked < total && ready < count; ++checked) {
                    state.cursor %= total;
                    auto& entry = state.registered[state.cursor++];
                    const auto available = registration_events(entry, native_wait);
                    if (!available) continue;
                    events[ready++] = {available, entry.event.data};
                    if (entry.event.events & EPOLLONESHOT) entry.enabled = false;
                }
            }
            if (ready || timeout == 0) return ready;
            const int waited = wait_for_poll_change(revision, started, timeout, native_wait);
            if (waited <= 0) return waited;
        }
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int ppoll(struct pollfd* fds, nfds_t count, const bionic_timespec* timeout,
          const bionic_sigset_t* mask) {
    if (timeout && (timeout->tv_sec < 0 || timeout->tv_nsec < 0 || timeout->tv_nsec >= 1000000000))
        return fail(22);
    if (mask) {
        bionic_sigset_t current{};
        if (sigprocmask(BIONIC_SIG_SETMASK, nullptr, &current) < 0) return -1;
        if (current != *mask) return fail(95);
    }
    if (!timeout) return poll(fds, count, -1);
    int64_t seconds = timeout->tv_sec;
    while (seconds > INT_MAX / 1000 - 1) {
        constexpr int chunk = INT_MAX / 1000 - 1;
        const int ready = poll(fds, count, chunk * 1000);
        if (ready != 0) return ready;
        seconds -= chunk;
    }
    return poll(fds, count, static_cast<int>(seconds * 1000 + (timeout->tv_nsec + 999999) / 1000000));
}

int poll(struct pollfd* fds, nfds_t count, int timeout) {
    if (count > INT_MAX) return fail(22);
    if (count && !fds) return fail(14);
    const auto started = GetTickCount64();
    try {
        for (;;) {
            auto revision = std::atomic_ref(poll_revision).load(std::memory_order_acquire);
            int ready = 0;
            bool native_wait = false;
            for (nfds_t i = 0; i < count; ++i) {
                auto& item = fds[i];
                item.revents = 0;
                if (item.fd < 0) continue;
                const auto file = descriptors().get(item.fd);
                item.revents = file ? poll_events(*file, item.events, native_wait) : POLLNVAL;
                if (item.revents) ++ready;
            }
            if (ready || timeout == 0) return ready;
            const int waited = wait_for_poll_change(revision, started, timeout, native_wait);
            if (waited <= 0) return waited;
        }
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

uint64_t android_fdsan_get_owner_tag(int fd) {
    return descriptors().owner_tag(fd);
}

uint64_t android_fdsan_create_owner_tag(int type, uint64_t value) {
    if (!value) return 0;
    if (type < 0 || type > 255) bionic_abort();
    return (static_cast<uint64_t>(type) << 56) | (value & UINT64_C(0x00ffffffffffffff));
}

uint8_t android_fdsan_get_tag_type(uint64_t tag) {
    return static_cast<uint8_t>(tag >> 56);
}

uint64_t android_fdsan_get_tag_value(uint64_t tag) {
    return tag & UINT64_C(0x00ffffffffffffff);
}

int android_fdsan_close_with_tag(int fd, uint64_t tag) {
    const int result = descriptors().remove(fd, tag);
    if (result == 0) notify_poll();
    return result;
}

void android_fdsan_exchange_owner_tag(int fd, uint64_t expected, uint64_t replacement) {
    if (!descriptors().exchange_owner_tag(fd, expected, replacement)) {
        std::fputs("fdsan: guest descriptor ownership mismatch\n", stderr);
        bionic_abort();
    }
}

int close(int fd) {
    try {
        return descriptors().remove(fd);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int dup(int fd) {
    try {
        return descriptors().duplicate_at_least(fd, 0, 0);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int dup2(int old_fd, int new_fd) {
    if (new_fd < 0) return fail(9);
    try {
        return descriptors().duplicate_to(old_fd, new_fd, 0);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int dup3(int old_fd, int new_fd, int flags) {
    if (old_fd == new_fd || (flags & ~O_CLOEXEC)) return fail(22);
    if (new_fd < 0) return fail(9);
    try {
        return descriptors().duplicate_to(old_fd, new_fd, flags & O_CLOEXEC ? FD_CLOEXEC : 0);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

// The SysV x64 ABI places the optional integer argument in the third argument
// register. The export alias keeps the public variadic declaration.
static_assert(sizeof(bionic_flock) == 32);

namespace {

int fcntl_lock(int fd, int command, uintptr_t argument) {
    if (!argument) return fail(14);
    auto* requested = reinterpret_cast<bionic_flock*>(argument);
    if (requested->l_type != F_RDLCK && requested->l_type != F_WRLCK &&
        requested->l_type != F_UNLCK) return fail(22);
    if (requested->l_whence != SEEK_SET && requested->l_whence != SEEK_CUR &&
        requested->l_whence != SEEK_END) return fail(22);
    try {
        const auto file = descriptors().get(fd);
        if (!file) return fail(9);
        if (file->kind != NodeKind::handle || file->directory ||
            GetFileType(file->handle) != FILE_TYPE_DISK) return fail(95);
        const auto process_lock = get_process_lock_file(*file);
        if (!process_lock) return fail(windows_error(GetLastError()));
        std::lock_guard process_lock_guard(process_lock->mutex);

        int64_t start = requested->l_start;
        if (requested->l_whence == SEEK_CUR) {
            std::lock_guard io_lock(file->io);
            if ((start > 0 && file->position > INT64_MAX - start) ||
                (start < 0 && file->position < INT64_MIN - start)) return fail(22);
            start += file->position;
        } else if (requested->l_whence == SEEK_END) {
            LARGE_INTEGER size{};
            if (!GetFileSizeEx(file->handle, &size)) return fail(windows_error(GetLastError()));
            if ((start > 0 && size.QuadPart > INT64_MAX - start) ||
                (start < 0 && size.QuadPart < INT64_MIN - start)) return fail(22);
            start += size.QuadPart;
        }
        int64_t length = requested->l_len;
        if (length < 0) {
            if (length == INT64_MIN) return fail(22);
            if (start < -length) return fail(22);
            start += length;
            length = -length;
        }
        if (start < 0 || (length > 0 && start > INT64_MAX - length)) return fail(22);

        OVERLAPPED range{};
        const uint64_t offset = static_cast<uint64_t>(start);
        range.Offset = static_cast<DWORD>(offset);
        range.OffsetHigh = static_cast<DWORD>(offset >> 32);
        const DWORD length_low = length == 0 ? MAXDWORD : static_cast<DWORD>(length);
        const DWORD length_high = length == 0 ? MAXDWORD : static_cast<DWORD>(
            static_cast<uint64_t>(length) >> 32);
        if (command == F_GETLK) {
            // LockFileEx does not expose the conflicting process or lock type;
            // report no conflict rather than fabricating Linux l_pid metadata.
            requested->l_type = F_UNLCK;
            requested->l_pid = 0;
            return 0;
        }
        const auto key = std::pair{offset, static_cast<uint64_t>(length)};
        auto held = process_lock->ranges.find(key);
        if (requested->l_type == F_UNLCK) {
            const unsigned char lock_types = held == process_lock->ranges.end() ? 0 : held->second;
            const int unlock_count = ((lock_types & 1) != 0) + ((lock_types & 2) != 0);
            const int attempts = unlock_count == 0 ? 1 : unlock_count;
            for (int index = 0; index < attempts; ++index) {
                if (UnlockFileEx(process_lock->handle, 0, length_low, length_high, &range)) continue;
                const DWORD error = GetLastError();
                if (error != ERROR_NOT_LOCKED) return fail(windows_error(error));
            }
            if (held != process_lock->ranges.end()) process_lock->ranges.erase(held);
            return 0;
        }
        bool inserted = false;
        if (held == process_lock->ranges.end()) {
            const auto slot = process_lock->ranges.try_emplace(key, 0);
            held = slot.first;
            inserted = slot.second;
        }
        const bool wants_write = requested->l_type == F_WRLCK;
        const unsigned char wanted = wants_write ? 2 : 1;
        unsigned char existing = held->second;
        if (wants_write && (existing & wanted) != 0) return 0;
        if (!wants_write && existing == 1) return 0;
        const bool restore_shared = wants_write && existing == 1;
        if (restore_shared) {
            // Windows does not support an atomic shared-to-exclusive conversion.
            // Drop this process's shared range before asking the kernel for the
            // exclusive lock, then restore it if another process wins the race.
            if (!UnlockFileEx(process_lock->handle, 0, length_low, length_high, &range)) {
                const DWORD error = GetLastError();
                if (error != ERROR_NOT_LOCKED) return fail(windows_error(error));
            }
            existing = 0;
            held->second = 0;
        }
        if (!wants_write && existing == 3) {
            if (!UnlockFileEx(process_lock->handle, 0, length_low, length_high, &range)) {
                const DWORD error = GetLastError();
                return fail(windows_error(error));
            }
            held->second = 1;
            return 0;
        }

        DWORD lock_flags = wants_write ? LOCKFILE_EXCLUSIVE_LOCK : 0;
        if (command == F_SETLK) lock_flags |= LOCKFILE_FAIL_IMMEDIATELY;
        if (LockFileEx(process_lock->handle, lock_flags, 0, length_low, length_high, &range)) {
            existing |= wanted;
            if (!wants_write && (existing & 2) != 0) {
                // LockFileEx allows an overlapping shared lock on the same handle.
                // Releasing the exclusive lock leaves the shared lock in place,
                // matching an fcntl downgrade from F_WRLCK to F_RDLCK.
                if (!UnlockFileEx(process_lock->handle, 0, length_low, length_high, &range)) {
                    const DWORD error = GetLastError();
                    held->second = existing;
                    return fail(windows_error(error));
                }
                existing &= static_cast<unsigned char>(~2);
            }
            held->second = existing;
            return 0;
        }
        const DWORD error = GetLastError();
        if (error == ERROR_IO_PENDING && command == F_SETLKW) {
            DWORD transferred{};
            if (GetOverlappedResult(process_lock->handle, &range, &transferred, TRUE)) {
                existing |= wanted;
                held->second = existing;
                return 0;
            }
            const DWORD wait_error = GetLastError();
            if (restore_shared) {
                OVERLAPPED restore{};
                restore.Offset = static_cast<DWORD>(offset);
                restore.OffsetHigh = static_cast<DWORD>(offset >> 32);
                if (LockFileEx(process_lock->handle, LOCKFILE_FAIL_IMMEDIATELY, 0,
                               length_low, length_high, &restore)) {
                    held->second = 1;
                } else {
                    process_lock->ranges.erase(held);
                }
            } else if (inserted) {
                process_lock->ranges.erase(held);
            }
            return fail(windows_error(wait_error));
        }
        if (restore_shared) {
            OVERLAPPED restore{};
            restore.Offset = static_cast<DWORD>(offset);
            restore.OffsetHigh = static_cast<DWORD>(offset >> 32);
            if (LockFileEx(process_lock->handle, LOCKFILE_FAIL_IMMEDIATELY, 0,
                           length_low, length_high, &restore)) {
                held->second = 1;
            } else {
                process_lock->ranges.erase(held);
            }
        } else if (inserted) {
            process_lock->ranges.erase(held);
        }
        return fail(error == ERROR_LOCK_VIOLATION || error == ERROR_IO_PENDING
            ? 11 : windows_error(error));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

} // namespace

extern "C" BIONIC_CALL int bionic_fcntl_impl(int fd, int command, uintptr_t argument) {
    try {
        switch (command) {
        case F_DUPFD:
        case F_DUPFD_CLOEXEC:
            return descriptors().duplicate_at_least(fd, argument,
                                                     command == F_DUPFD_CLOEXEC ? FD_CLOEXEC : 0);
        case F_GETFD:
        case F_SETFD:
            return descriptors().descriptor_flags(fd, command == F_SETFD, argument);
        case F_GETFL: {
            const auto file = descriptors().get(fd);
            return file ? file->flags & (O_ACCMODE | O_APPEND | O_NONBLOCK | O_LARGEFILE |
                                         O_DIRECTORY) : fail(9);
        }
        case F_SETFL: {
            const auto file = descriptors().get(fd);
            if (!file) return fail(9);
            constexpr int mutable_flags = O_APPEND | O_NONBLOCK;
            int current = file->flags.load();
            do {
                if (file->socket &&
                    ((current ^ static_cast<int>(argument)) & O_NONBLOCK) &&
                    bionic::vfs::socket_set_nonblocking(
                        *file->socket, (static_cast<int>(argument) & O_NONBLOCK) != 0) != 0)
                    return -1;
            } while (!file->flags.compare_exchange_weak(
                current, (current & ~mutable_flags) | (static_cast<int>(argument) & mutable_flags)));
            return 0;
        }
        case F_GETLK:
        case F_SETLK:
        case F_SETLKW:
            return fcntl_lock(fd, command, argument);
        default:
            return fail(descriptors().get(fd) ? 22 : 9);
        }
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

// Like fcntl, the variadic guest entry point forwards its third SysV register.
extern "C" BIONIC_CALL int bionic_ioctl_impl(int fd, int request, uintptr_t argument) {
    try {
        const auto file = descriptors().get(fd);
        if (!file) return fail(9);
        if (file->kind == NodeKind::binder) {
            // Linux x86-64 Binder UAPI. Transactions need a Binder service backend.
            switch (static_cast<unsigned>(request)) {
            case winand::ipc::binder::kernel::binder_version: {
                if (!argument) return fail(14);
                constexpr int32_t protocol = 8;
                SIZE_T written{};
                if (!WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(argument),
                                        &protocol, sizeof(protocol), &written) || written != sizeof(protocol))
                    return fail(14);
                return 0;
            }
            case winand::ipc::binder::kernel::binder_set_max_threads:
            case winand::ipc::binder::kernel::binder_enable_oneway_spam_detection:
                return argument ? 0 : fail(14);
            case winand::ipc::binder::kernel::binder_write_read: {
                if (!argument || !file->broker_lease) return fail(14);
                BinderWriteRead64 write_read{};
                SIZE_T copied{};
                if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(argument),
                        &write_read, sizeof(write_read), &copied) || copied != sizeof(write_read))
                    return fail(14);
                constexpr size_t request_limit = winand::ipc::binder_transport_max_buffer -
                    sizeof(winand::ipc::BinderTransportRequest);
                if (write_read.write_size > request_limit ||
                    write_read.read_size > winand::ipc::binder_transport_max_buffer ||
                    (write_read.write_size && !write_read.write_buffer) ||
                    (write_read.read_size && !write_read.read_buffer)) return fail(22);

                winand::ipc::BinderTransportRequest header{
                    winand::ipc::binder_transport_magic,
                    winand::ipc::binder_transport_version,
                    winand::ipc::binder_transport_write_read,
                    static_cast<uint32_t>(write_read.write_size),
                    static_cast<uint32_t>(write_read.read_size)};
                std::vector<std::byte> packet(sizeof(header) + static_cast<size_t>(write_read.write_size));
                std::memcpy(packet.data(), &header, sizeof(header));
                if (write_read.write_size &&
                    (!ReadProcessMemory(GetCurrentProcess(),
                        reinterpret_cast<const void*>(write_read.write_buffer),
                        packet.data() + sizeof(header), static_cast<SIZE_T>(write_read.write_size),
                        &copied) || copied != write_read.write_size)) return fail(14);
#if !defined(NDEBUG)
                {
                    if (trace_binder_transactions()) {
                        size_t trace_cursor = sizeof(header);
                        const size_t trace_end = sizeof(header) +
                            static_cast<size_t>(write_read.write_size);
                        while (trace_cursor < trace_end) {
                            uint32_t command{};
                            std::memcpy(&command, packet.data() + trace_cursor, sizeof(command));
                            trace_cursor += sizeof(command);
                            const size_t payload_size =
                                winand::ipc::binder::kernel::PayloadSize(command);
                            if (payload_size > trace_end - trace_cursor) break;
                            if ((command == winand::ipc::binder::kernel::bc_transaction ||
                                 command == winand::ipc::binder::kernel::bc_reply) &&
                                payload_size == sizeof(
                                    winand::ipc::binder::kernel::BinderTransactionData64)) {
                                winand::ipc::binder::kernel::BinderTransactionData64 transaction{};
                                std::memcpy(&transaction, packet.data() + trace_cursor,
                                            sizeof(transaction));
                                if (transaction.offsets_size) {
                                    std::fprintf(stderr,
                                        "[WinAnd Binder] tx has objects handle=%u code=0x%08x offsets=%llu\n",
                                        transaction.target_handle, transaction.code,
                                        static_cast<unsigned long long>(transaction.offsets_size));
                                    std::fflush(stderr);
                                }
                            }
                            trace_cursor += payload_size;
                        }
                    }
                }
#endif
                release_binder_buffers(file, std::span<const std::byte>(
                    packet.data() + sizeof(header), static_cast<size_t>(write_read.write_size)));
                const size_t command_end = packet.size();
                for (size_t cursor = sizeof(header); cursor < command_end;) {
                    uint32_t command{};
                    if (command_end - cursor < sizeof(command)) return fail(22);
                    std::memcpy(&command, packet.data() + cursor, sizeof(command));
                    cursor += sizeof(command);
                    if (!winand::ipc::binder::kernel::IsWriteCommand(command)) return fail(22);
                    const size_t command_size = winand::ipc::binder::kernel::PayloadSize(command);
                    if (command_size > command_end - cursor) return fail(22);
                    if (command == winand::ipc::binder::kernel::bc_transaction ||
                        command == winand::ipc::binder::kernel::bc_reply) {
                        // Flatten the two guest buffers into the broker envelope.
                        for (size_t field = 0; field < 2; ++field) {
                            const size_t size_field = cursor + offsetof(
                                winand::ipc::binder::kernel::BinderTransactionData64, data_size) +
                                field * sizeof(uint64_t);
                            const size_t address_field = cursor + offsetof(
                                winand::ipc::binder::kernel::BinderTransactionData64, buffer) +
                                field * sizeof(uint64_t);
                            uint64_t length{}, address{};
                            std::memcpy(&length, packet.data() + size_field, sizeof(length));
                            std::memcpy(&address, packet.data() + address_field, sizeof(address));
                            if (length > winand::ipc::binder_transport_max_buffer - packet.size() ||
                                (field == 1 && length % sizeof(uint64_t) != 0)) return fail(22);
                            const uint64_t offset = length ? packet.size() : 0;
                            if (length) {
                                packet.resize(packet.size() + static_cast<size_t>(length));
                                if (!address || !ReadProcessMemory(GetCurrentProcess(),
                                        reinterpret_cast<const void*>(address), packet.data() + offset,
                                        static_cast<SIZE_T>(length), &copied) || copied != length)
                                    return fail(14);
                            }
                            std::memcpy(packet.data() + address_field, &offset, sizeof(offset));
                        }
                    }
                    cursor += command_size;
                }
#if !defined(NDEBUG)
                {
                    if (trace_binder_transactions()) {
                        size_t log_cursor = sizeof(header);
                        const size_t commands_end = sizeof(header) +
                            static_cast<size_t>(write_read.write_size);
                        while (log_cursor < commands_end) {
                        uint32_t command{};
                        std::memcpy(&command, packet.data() + log_cursor, sizeof(command));
                        log_cursor += sizeof(command);
                        const size_t payload_size =
                            winand::ipc::binder::kernel::PayloadSize(command);
                        if (payload_size > commands_end - log_cursor) break;
                        if (command == winand::ipc::binder::kernel::bc_transaction &&
                            payload_size == sizeof(winand::ipc::binder::kernel::BinderTransactionData64)) {
                            const auto* transaction = packet.data() + log_cursor;
                            uint32_t target_handle{};
                            uint32_t transaction_code{};
                            uint64_t data_size{};
                            uint64_t data_offset{};
                            std::memcpy(&target_handle, transaction, sizeof(target_handle));
                            std::memcpy(&transaction_code, transaction + 16, sizeof(transaction_code));
                            std::memcpy(&data_size, transaction + offsetof(
                                winand::ipc::binder::kernel::BinderTransactionData64, data_size),
                                sizeof(data_size));
                            std::memcpy(&data_offset, transaction + offsetof(
                                winand::ipc::binder::kernel::BinderTransactionData64, buffer),
                                sizeof(data_offset));
                            char diagnostic[160]{};
                            std::snprintf(diagnostic, sizeof(diagnostic),
                                "[WinAnd Binder] tx handle=%u code=0x%08x bytes=%llu\n",
                                target_handle, transaction_code,
                                static_cast<unsigned long long>(write_read.write_size));
                            std::fprintf(stderr, "%s", diagnostic);
#if !defined(NDEBUG)
                            if (trace_binder_transactions() && data_offset <= packet.size() &&
                                data_size <= packet.size() - data_offset) {
                                const auto parcel = std::span<const std::byte>(packet).subspan(
                                    static_cast<size_t>(data_offset), static_cast<size_t>(data_size));
                                size_t offset = 3 * sizeof(uint32_t);
                                int32_t length{};
                                if (parcel.size() >= offset + sizeof(length)) {
                                    std::memcpy(&length, parcel.data() + offset, sizeof(length));
                                    offset += sizeof(length);
                                    if (length > 0 && length <= 1024 &&
                                        static_cast<size_t>(length) <=
                                            (parcel.size() - offset) / sizeof(char16_t)) {
                                        std::array<char, 1025> interface_name{};
                                        for (int32_t i = 0; i < length; ++i) {
                                            char16_t character{};
                                            std::memcpy(&character,
                                                parcel.data() + offset +
                                                    static_cast<size_t>(i) * sizeof(character),
                                                sizeof(character));
                                            interface_name[static_cast<size_t>(i)] =
                                                character >= 0x20 && character <= 0x7e
                                                    ? static_cast<char>(character) : '?';
                                        }
                                        std::fprintf(stderr,
                                            "[WinAnd Binder] tx interface=%s handle=%u code=0x%08x data=%llu\n",
                                            interface_name.data(), target_handle, transaction_code,
                                            static_cast<unsigned long long>(data_size));
                                        std::fflush(stderr);
                                    }
                                }
                            }
#endif
                            if (target_handle == 0 && transaction_code == 4 &&
                                data_offset <= packet.size() &&
                                data_size <= packet.size() - data_offset) {
                                const auto parcel = std::span<const std::byte>(packet).subspan(
                                    static_cast<size_t>(data_offset), static_cast<size_t>(data_size));
                                size_t offset = 3 * sizeof(uint32_t);
                                auto print_string = [&](bool label) {
                                    uint32_t length{};
                                    if (offset > parcel.size() ||
                                        parcel.size() - offset < sizeof(length)) return false;
                                    std::memcpy(&length, parcel.data() + offset, sizeof(length));
                                    offset += sizeof(length);
                                    if (length > (parcel.size() - offset) / sizeof(char16_t))
                                        return false;
                                    if (label)
                                        std::fprintf(stderr, "[WinAnd Binder] lookup service=");
                                    for (uint32_t i = 0; i < length; ++i) {
                                        char16_t character{};
                                        std::memcpy(&character,
                                            parcel.data() + offset + i * sizeof(character),
                                            sizeof(character));
                                        if (label) std::fputc(
                                            character >= 0x20 && character <= 0x7e
                                                ? static_cast<int>(character) : '?', stderr);
                                    }
                                    offset += (static_cast<size_t>(length) + 1) *
                                        sizeof(char16_t);
                                    offset = (offset + 3) & ~size_t{3};
                                    return offset <= parcel.size();
                                };
                                if (print_string(false) && print_string(true))
                                    std::fputc('\n', stderr);
                            }
                        }
                        log_cursor += payload_size;
                        }
                        std::fflush(stderr);
                    }
                }
#endif

                std::vector<std::byte> response;
                try {
                    response = file->broker_lease->Exchange(packet);
                } catch (const std::bad_alloc&) {
                    return fail(12);
                } catch (...) {
                    return fail(5);
                }
                if (response.size() < sizeof(winand::ipc::BinderTransportReply)) return fail(5);
                winand::ipc::BinderTransportReply result{};
                std::memcpy(&result, response.data(), sizeof(result));
#if !defined(NDEBUG)
                {
                    if (trace_binder_transactions()) {
                        uint32_t first_reply = 0;
                        uint32_t second_reply = 0;
                        if (result.read_bytes >= 4)
                            std::memcpy(&first_reply, response.data() + sizeof(result), 4);
                        if (result.read_bytes >= 8)
                            std::memcpy(&second_reply, response.data() + sizeof(result) + 4, 4);
                        char diagnostic[192]{};
                        std::snprintf(diagnostic, sizeof(diagnostic),
                            "[WinAnd Binder] reply status=%d write=%u read=%u payload=%u commands=0x%08x,0x%08x\n",
                            result.status, result.write_consumed, result.read_bytes, result.payload_bytes,
                            first_reply, second_reply);
                        std::fprintf(stderr, "%s", diagnostic);
                        std::fflush(stderr);
                    }
                }
#endif
                if (result.magic != winand::ipc::binder_transport_magic ||
                    result.version != winand::ipc::binder_transport_version ||
                    result.operation != winand::ipc::binder_transport_write_read ||
                    result.read_bytes > write_read.read_size ||
                    result.payload_bytes > winand::ipc::binder_transport_max_buffer ||
                    result.ancillary_bytes > winand::ipc::binder_transport_max_buffer ||
                    response.size() != sizeof(result) + result.read_bytes + result.payload_bytes +
                        result.ancillary_bytes)
                    return fail(5);
                if (result.status) return fail(result.status);

                std::vector<winand::ipc::BinderTransportFdRecord> fd_records;
                const std::byte* ancillary = response.data() + sizeof(result) +
                    result.read_bytes + result.payload_bytes;
                if (result.ancillary_bytes) {
                    if (result.ancillary_bytes < sizeof(winand::ipc::BinderTransportAncillaryHeader))
                        return fail(5);
                    winand::ipc::BinderTransportAncillaryHeader ancillary_header{};
                    std::memcpy(&ancillary_header, ancillary, sizeof(ancillary_header));
                    if (ancillary_header.fd_count > 1024 ||
                        ancillary_header.records_bytes != ancillary_header.fd_count *
                            sizeof(winand::ipc::BinderTransportFdRecord) ||
                        ancillary_header.records_bytes > result.ancillary_bytes - sizeof(ancillary_header))
                        return fail(5);
                    fd_records.resize(ancillary_header.fd_count);
                    if (!fd_records.empty())
                        std::memcpy(fd_records.data(), ancillary + sizeof(ancillary_header),
                                    ancillary_header.records_bytes);
                    const size_t minimum_data_offset = sizeof(ancillary_header) +
                        ancillary_header.records_bytes;
                    for (size_t index = 0; index < fd_records.size(); ++index) {
                        const auto& record = fd_records[index];
                        if (record.protocol_info_size == 0 ||
                            record.reserved != 0 ||
                            (record.flags & ~winand::ipc::binder_transport_fd_fixed_224_byte_records) != 0 ||
                            record.protocol_info_offset < minimum_data_offset ||
                            record.protocol_info_offset > result.ancillary_bytes ||
                            record.protocol_info_size > result.ancillary_bytes -
                                record.protocol_info_offset) return fail(5);
                        for (size_t prior = 0; prior < index; ++prior) {
                            if (fd_records[prior].object_offset == record.object_offset)
                                return fail(5);
                        }
                    }
                }

                struct TransferredFdGuard {
                    std::vector<int> descriptors;
                    bool released = false;
                    ~TransferredFdGuard() {
                        if (!released) for (const int descriptor : descriptors) close(descriptor);
                    }
                } transferred_fds;

                void* reply_allocation = nullptr;
                if (result.payload_bytes) {
                    reply_allocation = HeapAlloc(GetProcessHeap(), 0, result.payload_bytes);
                    if (!reply_allocation) return fail(12);
                    std::memcpy(reply_allocation,
                        response.data() + sizeof(result) + result.read_bytes,
                        result.payload_bytes);
                    size_t cursor = 0;
                    bool registered = false;
                    while (cursor < result.read_bytes) {
                        if (result.read_bytes - cursor < sizeof(uint32_t)) {
                            HeapFree(GetProcessHeap(), 0, reply_allocation);
                            return fail(5);
                        }
                        uint32_t command{};
                        std::memcpy(&command, response.data() + sizeof(result) + cursor,
                                    sizeof(command));
                        cursor += sizeof(command);
                        if (!winand::ipc::binder::kernel::IsReadCommand(command)) {
                            HeapFree(GetProcessHeap(), 0, reply_allocation);
                            return fail(5);
                        }
                        const size_t command_size =
                            winand::ipc::binder::kernel::PayloadSize(command);
                        if (command == winand::ipc::binder::kernel::br_reply ||
                            command == winand::ipc::binder::kernel::br_transaction) {
                            if (registered || command_size != sizeof(
                                    winand::ipc::binder::kernel::BinderTransactionData64) ||
                                result.read_bytes - cursor < command_size) {
                                HeapFree(GetProcessHeap(), 0, reply_allocation);
                                return fail(5);
                            }
                            const size_t transaction_offset = sizeof(result) + cursor;
                            uint64_t data_size{}, offsets_size{}, data_offset{}, offsets_offset{};
                            std::memcpy(&data_size, response.data() + transaction_offset + 32, 8);
                            std::memcpy(&offsets_size, response.data() + transaction_offset + 40, 8);
                            std::memcpy(&data_offset, response.data() + transaction_offset + 48, 8);
                            std::memcpy(&offsets_offset, response.data() + transaction_offset + 56, 8);
                            if (data_size || offsets_size) {
                                if (!data_size || data_offset > result.payload_bytes ||
                                    data_size > result.payload_bytes - data_offset ||
                                    offsets_offset > result.payload_bytes ||
                                    offsets_size > result.payload_bytes - offsets_offset) {
                                    HeapFree(GetProcessHeap(), 0, reply_allocation);
                                    return fail(5);
                                }
                                const uintptr_t data_address = reinterpret_cast<uintptr_t>(reply_allocation) +
                                    static_cast<uintptr_t>(data_offset);
                                const uintptr_t offsets_address = reinterpret_cast<uintptr_t>(reply_allocation) +
                                    static_cast<uintptr_t>(offsets_offset);
                                if (offsets_size % sizeof(uint64_t) != 0) {
                                    HeapFree(GetProcessHeap(), 0, reply_allocation);
                                    return fail(5);
                                }
                                auto* parcel_data = static_cast<std::byte*>(reply_allocation) +
                                    static_cast<size_t>(data_offset);
                                const auto* parcel_offsets = static_cast<const std::byte*>(reply_allocation) +
                                    static_cast<size_t>(offsets_offset);
                                if (command == winand::ipc::binder::kernel::br_reply &&
                                    data_size >= 2 * sizeof(uint32_t) +
                                        sizeof(winand::ipc::binder::ActivityLaunchReplyHeader)) {
                                    uint32_t launch_magic{};
                                    std::memcpy(&launch_magic, parcel_data + 2 * sizeof(uint32_t),
                                                sizeof(launch_magic));
                                    if (launch_magic == winand::ipc::binder::activity_launch_reply_magic &&
                                        !capture_activity_launch({parcel_data,
                                            static_cast<size_t>(data_size)})) {
                                        HeapFree(GetProcessHeap(), 0, reply_allocation);
                                        return fail(5);
                                    }
                                }
                                std::vector<bool> used_fd_records(fd_records.size(), false);
                                for (size_t offset_index = 0;
                                     offset_index < offsets_size / sizeof(uint64_t); ++offset_index) {
                                    uint64_t object_offset{};
                                    std::memcpy(&object_offset,
                                        parcel_offsets + offset_index * sizeof(object_offset),
                                        sizeof(object_offset));
                                    if (object_offset > data_size || data_size - object_offset <
                                        sizeof(winand::ipc::binder::kernel::FlatBinderObject64)) {
                                        HeapFree(GetProcessHeap(), 0, reply_allocation);
                                        return fail(5);
                                    }
                                    uint32_t object_type{};
                                    std::memcpy(&object_type, parcel_data + object_offset,
                                                sizeof(object_type));
#if !defined(NDEBUG)
                                    if (trace_binder_transactions()) {
                                        std::fprintf(stderr,
                                            "[WinAnd Binder] reply object offset=%llu type=0x%08x\n",
                                            static_cast<unsigned long long>(object_offset), object_type);
                                    }
#endif
                                    if (object_type != winand::ipc::binder::kernel::file_descriptor_object_type)
                                        continue;
                                    const auto record = std::find_if(fd_records.begin(), fd_records.end(),
                                        [object_offset](const auto& item) {
                                            return item.object_offset == object_offset;
                                        });
                                    if (record == fd_records.end()) {
                                        HeapFree(GetProcessHeap(), 0, reply_allocation);
                                        return fail(5);
                                    }
                                    const size_t record_index = static_cast<size_t>(
                                        record - fd_records.begin());
                                    if (used_fd_records[record_index]) {
                                        HeapFree(GetProcessHeap(), 0, reply_allocation);
                                        return fail(5);
                                    }
                                    const int guest_fd = bionic_socket_import_protocol_info(
                                        ancillary + record->protocol_info_offset,
                                        record->protocol_info_size, record->flags);
                                    if (guest_fd < 0) {
                                        HeapFree(GetProcessHeap(), 0, reply_allocation);
                                        return -1;
                                    }
#if !defined(NDEBUG)
                                    if (trace_binder_transactions()) {
                                        std::fprintf(stderr,
                                            "[WinAnd Binder] imported reply fd offset=%llu guest_fd=%d\n",
                                            static_cast<unsigned long long>(object_offset), guest_fd);
                                    }
#endif
                                    transferred_fds.descriptors.push_back(guest_fd);
                                    used_fd_records[record_index] = true;
                                    std::memcpy(parcel_data + object_offset + 8, &guest_fd,
                                                sizeof(guest_fd));
                                }
                                if (std::find(used_fd_records.begin(), used_fd_records.end(), false) !=
                                    used_fd_records.end()) {
                                    HeapFree(GetProcessHeap(), 0, reply_allocation);
                                    return fail(5);
                                }
                                std::memcpy(response.data() + transaction_offset + 48,
                                            &data_address, sizeof(data_address));
                                std::memcpy(response.data() + transaction_offset + 56,
                                            &offsets_address, sizeof(offsets_address));
                                try {
                                    std::lock_guard lock(file->binder_buffer_mutex);
                                    file->binder_buffers.emplace(data_address, reply_allocation);
                                } catch (const std::bad_alloc&) {
                                    HeapFree(GetProcessHeap(), 0, reply_allocation);
                                    return fail(12);
                                }
                                registered = true;
                            }
                            cursor += command_size;
                        } else {
                            if (command_size > result.read_bytes - cursor) {
                                HeapFree(GetProcessHeap(), 0, reply_allocation);
                                return fail(5);
                            }
                            cursor += command_size;
                        }
                    }
                    if (!registered) {
                        HeapFree(GetProcessHeap(), 0, reply_allocation);
                        return fail(5);
                    }
                }
                if (result.read_bytes &&
                    (!WriteProcessMemory(GetCurrentProcess(),
                        reinterpret_cast<void*>(write_read.read_buffer),
                        response.data() + sizeof(result), result.read_bytes, &copied) ||
                        copied != result.read_bytes)) return fail(14);
                write_read.write_consumed = result.write_consumed;
                write_read.read_consumed = result.read_bytes;
                if (!WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(argument),
                        &write_read, sizeof(write_read), &copied) || copied != sizeof(write_read))
                    return fail(14);
                transferred_fds.released = true;
                return 0;
            }
            default:
                return fail(25);
            }
        }
        if (!file->ashmem) return fail(25);
        std::lock_guard lock(file->io);
        auto& region = *file->ashmem;
        switch (static_cast<unsigned>(request)) {
        case ASHMEM_SET_SIZE:
            if (file->handle != INVALID_HANDLE_VALUE || argument > INT64_MAX) return fail(22);
            region.size = argument;
            return 0;
        case ASHMEM_GET_SIZE:
            if (region.size > INT_MAX) return fail(75);
            return static_cast<int>(region.size);
        case ASHMEM_SET_PROT_MASK:
            if (argument & ~static_cast<uintptr_t>(region.protection)) return fail(22);
            region.protection = static_cast<int>(argument);
            return 0;
        case ASHMEM_GET_PROT_MASK:
            return region.protection;
        case ASHMEM_SET_NAME: {
            if (file->handle != INVALID_HANDLE_VALUE) return fail(22);
            if (!argument) return fail(14);
            const auto* name = reinterpret_cast<const char*>(argument);
            const auto length = strnlen(name, region.name.size() - 1);
            region.name.fill('\0');
            std::memcpy(region.name.data(), name, length);
            return 0;
        }
        case ASHMEM_GET_NAME:
            if (!argument) return fail(14);
            std::memcpy(reinterpret_cast<void*>(argument), region.name.data(), region.name.size());
            return 0;
        default:
            return fail(25);
        }
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int pidfd_open(int pid, unsigned flags) {
    if (pid <= 0 || flags & ~PIDFD_NONBLOCK) return fail(22);
    try {
        auto file = std::make_shared<FileDescription>();
        file->handle = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
        if (file->handle == INVALID_HANDLE_VALUE || !file->handle) {
            const auto error = GetLastError();
            file->handle = INVALID_HANDLE_VALUE;
            return fail(error == ERROR_INVALID_PARAMETER ? 3 : windows_error(error));
        }
        file->kind = NodeKind::process;
        file->flags = O_RDONLY | O_CLOEXEC | (flags & PIDFD_NONBLOCK);
        return descriptors().insert(std::move(file));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int waitid(int type, unsigned id, bionic_siginfo_t* info, int options) {
    constexpr int supported = WEXITED | WNOHANG | WNOWAIT;
    if ((options & ~supported) || !(options & WEXITED)) return fail(22);
    if (!info) return fail(14);
    if (type != P_PID && type != P_PIDFD) return fail(22);
    if (type == P_PID && !id) return fail(22);
    try {
        std::shared_ptr<FileDescription> descriptor;
        FileDescription opened;
        HANDLE process;
        if (type == P_PIDFD) {
            descriptor = descriptors().get(static_cast<int>(id));
            if (!descriptor || descriptor->kind != NodeKind::process) return fail(9);
            process = descriptor->handle;
        } else {
            process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
            if (!process) return fail(10);
            opened.handle = process;
        }

        PROCESS_BASIC_INFORMATION basic{};
        if (NtQueryInformationProcess(process, ProcessBasicInformation, &basic, sizeof(basic), nullptr) < 0 ||
            reinterpret_cast<uintptr_t>(basic.Reserved3) != GetCurrentProcessId()) return fail(10);
        const auto pid = static_cast<uint32_t>(basic.UniqueProcessId);
        FILETIME created{}, exited{}, kernel{}, user{};
        if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return fail(10);
        const auto generation = (uint64_t{created.dwHighDateTime} << 32) | created.dwLowDateTime;
        static std::mutex reap_mutex;
        static std::map<uint32_t, uint64_t> reaped;
        const auto already_reaped = [&] {
            const auto entry = reaped.find(pid);
            return entry != reaped.end() && entry->second == generation;
        };
        {
            std::lock_guard lock(reap_mutex);
            if (already_reaped()) return fail(10);
        }
        const bool nonblocking = (options & WNOHANG) ||
            (descriptor && (descriptor->flags & O_NONBLOCK));
        const auto result = WaitForSingleObject(process, nonblocking ? 0 : INFINITE);
        if (result == WAIT_TIMEOUT) {
            if (!(options & WNOHANG)) return fail(11);
            *info = {};
            return 0;
        }
        DWORD status = 0;
        if (result != WAIT_OBJECT_0 || !GetExitCodeProcess(process, &status)) return fail(10);
        {
            std::lock_guard lock(reap_mutex);
            if (already_reaped()) return fail(10);
            if (!(options & WNOWAIT)) reaped.insert_or_assign(pid, generation);
        }
        *info = {};
        info->si_signo = 17; // SIGCHLD
        info->si_code = 1;   // CLD_EXITED
        // The SIGCHLD variant starts at offset 16 with pid, uid, and status.
        const uint32_t details[] = {pid, getuid(), status & 0xff};
        std::memcpy(reinterpret_cast<char*>(info) + offsetof(bionic_siginfo_t, si_addr),
                    details, sizeof(details));
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int memfd_create(const char* name, unsigned flags) {
    if (!name) return fail(14);
    const size_t length = strnlen(name, 250);
    if (length > 249 || (flags & ~(MFD_CLOEXEC | MFD_ALLOW_SEALING | MFD_HUGETLB))) return fail(22);
    if (flags & (MFD_ALLOW_SEALING | MFD_HUGETLB)) return fail(95);
    try {
        auto file = std::make_shared<FileDescription>();
        file->flags = O_RDWR | ((flags & MFD_CLOEXEC) ? O_CLOEXEC : 0);
        file->memfd = true;
        file->guest_path = "/memfd:" + std::string(name, length) + " (deleted)";
        wchar_t directory[MAX_PATH + 1]{};
        const DWORD directory_length = GetTempPathW(ARRAYSIZE(directory), directory);
        if (!directory_length || directory_length >= ARRAYSIZE(directory)) return fail(5);
        uint64_t token[2]{};
        for (int attempt = 0; attempt < 8; ++attempt) {
            if (getrandom(token, sizeof(token), 0) != sizeof(token)) return -1;
            wchar_t filename[64]{};
            swprintf_s(filename, L"winand-memfd-%016llx%016llx.tmp",
                       static_cast<unsigned long long>(token[0]), static_cast<unsigned long long>(token[1]));
            const auto path = std::wstring(directory, directory_length) + filename;
            file->handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | GENERIC_EXECUTE,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
                FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
            if (file->handle != INVALID_HANDLE_VALUE) return descriptors().insert(std::move(file));
            const auto error = GetLastError();
            if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) return fail(windows_error(error));
        }
        return fail(17);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int waitpid(int pid, int* status, int options) {
    if (options & ~(WNOHANG | WSTOPPED | WCONTINUED)) return fail(22);
    if (pid <= 0) return fail(95);
    bionic_siginfo_t info{};
    if (waitid(P_PID, static_cast<unsigned>(pid), &info, WEXITED | (options & WNOHANG)) < 0)
        return -1;
    if (!info.si_signo) return 0;
    uint32_t details[3]{};
    std::memcpy(details, reinterpret_cast<const char*>(&info) + offsetof(bionic_siginfo_t, si_addr),
                sizeof(details));
    if (status) *status = static_cast<int>((details[2] & 0xff) << 8);
    return static_cast<int>(details[0]);
}

int64_t read(int fd, void* buffer, size_t size) {
    try {
        auto file = descriptors().get(fd);
        if (!file || (file->flags & O_ACCMODE) == O_WRONLY) return fail(9);
        if (file->kind == NodeKind::ashmem) return fail(22);
        if (file->directory) return fail(21);
        if (file->epoll || file->kind == NodeKind::process) return fail(22);
        if (file->socket) return bionic::vfs::socket_receive(*file->socket, buffer, size, 0);
        if (file->timer) return read_timer(*file, buffer, size);
        if (file->inotify) return read_inotify(*file, buffer, size);
        if (file->event) {
            if (size < sizeof(eventfd_t)) return fail(22);
            return buffer ? read_event(*file, buffer, size) : fail(14);
        }
        if (size == 0 || file->kind == NodeKind::null_device) return 0;
        if (!buffer) return fail(14);
        const auto length = static_cast<DWORD>((std::min)(size, max_io));
        if (file->kind == NodeKind::random) {
            return getrandom(buffer, length, 0);
        }
        if (file->pipe) return read_pipe(*file, buffer, length);
        std::lock_guard lock(file->io);
        if (file->kind == NodeKind::snapshot) {
            const size_t copied = copy_snapshot(*file, buffer, length, file->position);
            file->position += copied;
            return static_cast<int64_t>(copied);
        }
        DWORD received;
        if (ReadFile(file->handle, buffer, length, &received, nullptr)) return received;
        const DWORD error = GetLastError();
        if (error == ERROR_HANDLE_EOF || error == ERROR_BROKEN_PIPE) return 0;
        return fail(windows_error(error));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

static int64_t write_description(const std::shared_ptr<FileDescription>& file, const void* buffer,
                                 size_t size, bool already_locked) {
    if ((file->flags & O_ACCMODE) == O_RDONLY) return fail(9);
    if (file->kind == NodeKind::ashmem) return fail(22);
    if (file->epoll) return fail(22);
    if (file->socket) return bionic::vfs::socket_send(*file->socket, buffer, size, 0);
    if (file->event) {
        if (size < sizeof(eventfd_t)) return fail(22);
        return buffer ? write_event(*file, buffer, size) : fail(14);
    }
    const auto length = static_cast<DWORD>((std::min)(size, max_io));
    if (length == 0 || file->kind == NodeKind::null_device) return length;
    if (!buffer) return fail(14);
    if (file->kind == NodeKind::random) return length;
    if (file->pipe) return write_pipe(*file, buffer, length);
    std::unique_lock lock(file->io, std::defer_lock);
    if (!already_locked) lock.lock();
    std::unique_lock append(append_mutex, std::defer_lock);
    if (file->flags & O_APPEND) {
        append.lock();
        if (!SetFilePointerEx(file->handle, {}, nullptr, FILE_END)) {
            return fail(windows_error(GetLastError()));
        }
    }
    DWORD written;
    bionic::vfs::MappedFileMutationGuard mutation(file->handle);
    if (!mutation) return fail(mutation.error());
    if (WriteFile(file->handle, buffer, length, &written, nullptr)) return written;
    return fail(windows_error(GetLastError()));
}

int64_t write(int fd, const void* buffer, size_t size) {
    try {
        const auto file = descriptors().get(fd);
        if (!file) return fail(9);
        return write_description(file, buffer, size, false);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

static int64_t send_file(const std::shared_ptr<FileDescription>& destination,
                         const std::shared_ptr<FileDescription>& source, int64_t* offset,
                         size_t count) {
    try {
        if (!source || !destination || (source->flags & O_ACCMODE) == O_WRONLY ||
            (destination->flags & O_ACCMODE) == O_RDONLY) return fail(9);
        if (source == destination || source->directory || destination->directory ||
            source->kind != NodeKind::handle || GetFileType(source->handle) != FILE_TYPE_DISK) {
            return fail(22);
        }
        std::scoped_lock lock(source->io, destination->io);
        if (destination->flags & O_APPEND) return fail(22);
        if (offset && *offset < 0) return fail(22);
        if (!count) return 0;

        LARGE_INTEGER initial{};
        if (!SetFilePointerEx(source->handle, {}, &initial, FILE_CURRENT))
            return fail(windows_error(GetLastError()));
        LARGE_INTEGER position = initial;
        if (offset) {
            position.QuadPart = *offset;
            if (!SetFilePointerEx(source->handle, position, nullptr, FILE_BEGIN))
                return fail(windows_error(GetLastError()));
        }

        std::array<char, 16384> buffer;
        const size_t limit = (std::min)(count, max_io);
        size_t transferred = 0;
        bool failed = false;
        while (transferred < limit) {
            const auto length = static_cast<DWORD>((std::min)(buffer.size(), limit - transferred));
            DWORD received = 0;
            if (!ReadFile(source->handle, buffer.data(), length, &received, nullptr)) {
                const DWORD error = GetLastError();
                if (error != ERROR_HANDLE_EOF) {
                    fail(windows_error(error));
                    failed = true;
                }
                break;
            }
            if (!received) break;
            const auto written = write_description(destination, buffer.data(), received, true);
            if (written < 0) {
                failed = true;
                break;
            }
            transferred += static_cast<size_t>(written);
            if (written != received) break;
        }
        position.QuadPart += static_cast<int64_t>(transferred);
        if (!SetFilePointerEx(source->handle, offset ? initial : position, nullptr, FILE_BEGIN)) {
            fail(windows_error(GetLastError()));
            failed = true;
        }
        if (offset) *offset = position.QuadPart;
        return transferred || !failed ? static_cast<int64_t>(transferred) : -1;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int64_t sendfile64(int out_fd, int in_fd, int64_t* offset, size_t count) {
    return send_file(descriptors().get(out_fd), descriptors().get(in_fd), offset, count);
}

int64_t bionic_splice(int in_fd, int64_t* offset_in, int out_fd, int64_t* offset_out,
                      size_t count, unsigned int flags) {
    if (flags & ~0x0fU) return fail(22);
    const auto source = descriptors().get(in_fd);
    const auto destination = descriptors().get(out_fd);
    if (!source || !destination || (source->flags & O_ACCMODE) == O_WRONLY ||
        (destination->flags & O_ACCMODE) == O_RDONLY) return fail(9);
    const bool input_pipe = source->kind == NodeKind::pipe;
    const bool output_pipe = destination->kind == NodeKind::pipe;
    if (!input_pipe && !output_pipe) return fail(22);
    if ((input_pipe && offset_in) || (output_pipe && offset_out)) return fail(29);
    if (input_pipe && output_pipe && source->pipe == destination->pipe) return fail(22);
    if (!count) return 0;
    constexpr unsigned nonblocking = 0x02;
    if (input_pipe || ((flags & nonblocking) && !(destination->flags & O_NONBLOCK)))
        return fail(95);
    return send_file(destination, source, offset_in, count);
}

int64_t sendfile(int out_fd, int in_fd, int64_t* offset, size_t count) {
    return sendfile64(out_fd, in_fd, offset, count);
}

int64_t pread64(int fd, void* buffer, size_t size, int64_t offset) {
    try {
        return positioned_io(fd, buffer, nullptr, size, offset, false);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int64_t pread(int fd, void* buffer, size_t size, int64_t offset) {
    return pread64(fd, buffer, size, offset);
}

int64_t pwrite64(int fd, const void* buffer, size_t size, int64_t offset) {
    try {
        return positioned_io(fd, nullptr, buffer, size, offset, true);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int64_t pwrite(int fd, const void* buffer, size_t size, int64_t offset) {
    return pwrite64(fd, buffer, size, offset);
}

int fallocate64(int fd, int mode, int64_t offset, int64_t length) {
    if (offset < 0 || length <= 0) return fail(22);
    if (length > INT64_MAX - offset) return fail(27);
    if (mode & ~FALLOC_FL_KEEP_SIZE) return fail(95);
    try {
        const auto file = descriptors().get(fd);
        if (!file || (file->flags & O_ACCMODE) == O_RDONLY) return fail(9);
        if (file->directory || file->kind != NodeKind::handle ||
            GetFileType(file->handle) != FILE_TYPE_DISK) return fail(95);

        std::lock_guard lock(file->io);
        FILE_BASIC_INFO basic{};
        FILE_STANDARD_INFO standard{};
        if (!GetFileInformationByHandleEx(file->handle, FileBasicInfo, &basic, sizeof(basic)) ||
            !GetFileInformationByHandleEx(file->handle, FileStandardInfo, &standard, sizeof(standard)))
            return fail(windows_error(GetLastError()));
        if (basic.FileAttributes & (FILE_ATTRIBUTE_SPARSE_FILE | FILE_ATTRIBUTE_COMPRESSED))
            return fail(95);

        const auto end = offset + length;
        const bool extends_file = !(mode & FALLOC_FL_KEEP_SIZE) &&
                                  end > standard.EndOfFile.QuadPart;
        std::unique_ptr<bionic::vfs::MappedFileMutationGuard> mutation;
        if (extends_file) {
            mutation = std::make_unique<bionic::vfs::MappedFileMutationGuard>(file->handle);
            if (!*mutation) return fail(mutation->error());
        }
        if (end > standard.AllocationSize.QuadPart) {
            FILE_ALLOCATION_INFO allocation{};
            allocation.AllocationSize.QuadPart = end;
            if (!SetFileInformationByHandle(file->handle, FileAllocationInfo, &allocation, sizeof(allocation)))
                return fail(windows_error(GetLastError()));
        }
        if (!(mode & FALLOC_FL_KEEP_SIZE)) {
            if (!GetFileInformationByHandleEx(file->handle, FileStandardInfo, &standard, sizeof(standard)))
                return fail(windows_error(GetLastError()));
            if (end > standard.EndOfFile.QuadPart) {
                FILE_END_OF_FILE_INFO target{};
                target.EndOfFile.QuadPart = end;
                if (!SetFileInformationByHandle(file->handle, FileEndOfFileInfo, &target, sizeof(target)))
                    return fail(windows_error(GetLastError()));
            }
        }
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int fallocate(int fd, int mode, int64_t offset, int64_t length) {
    return fallocate64(fd, mode, offset, length);
}

int posix_fallocate64(int fd, int64_t offset, int64_t length) {
    const int saved = guest_errno;
    const int result = fallocate64(fd, 0, offset, length) == 0 ? 0 : guest_errno;
    guest_errno = saved;
    return result;
}

int posix_fallocate(int fd, int64_t offset, int64_t length) {
    return posix_fallocate64(fd, offset, length);
}

int posix_fadvise64(int fd, int64_t offset, int64_t length, int advice) {
    const int saved_errno = guest_errno;
    int result = 0;
    if (offset < 0 || length < 0 || advice < POSIX_FADV_NORMAL || advice > POSIX_FADV_NOREUSE) {
        result = 22;
    } else {
        try {
            const auto file = descriptors().get(fd);
            if (!file) {
                result = 9;
            } else if (file->kind != NodeKind::handle || file->directory ||
                       GetFileType(file->handle) != FILE_TYPE_DISK) {
                result = 29;
            }
            // These hints are advisory. Windows has no equivalent required for
            // correctness, so valid requests on regular files are successful no-ops.
        } catch (const std::bad_alloc&) {
            result = 12;
        }
    }
    guest_errno = saved_errno;
    return result;
}

int posix_fadvise(int fd, int64_t offset, int64_t length, int advice) {
    return posix_fadvise64(fd, offset, length, advice);
}

int ftruncate64(int fd, int64_t length) {
    if (length < 0) return fail(22);
    try {
        const auto file = descriptors().get(fd);
        if (!file) return fail(9);
        if ((file->flags & O_ACCMODE) == O_RDONLY) return fail(22);
        if (file->directory || file->kind != NodeKind::handle ||
            GetFileType(file->handle) != FILE_TYPE_DISK) return fail(22);
        std::lock_guard lock(file->io);
        FILE_END_OF_FILE_INFO target{};
        target.EndOfFile.QuadPart = length;
        DWORD error = ERROR_SUCCESS;
        {
            bionic::vfs::MappedFileMutationGuard mutation(file->handle);
            if (!mutation) return fail(mutation.error());
            if (SetFileInformationByHandle(file->handle, FileEndOfFileInfo,
                                           &target, sizeof(target)))
                return 0;
            error = GetLastError();
        }
        if (error == ERROR_USER_MAPPED_FILE &&
            bionic::vfs::defer_mapped_file_truncate(file->handle, length))
            return 0;
        char trace[2]{};
        if (GetEnvironmentVariableA("WINAND_AOT_TRACE_EXCEPTIONS", trace,
                                    static_cast<DWORD>(sizeof(trace))) == 1 && trace[0] == '1') {
            char message[128]{};
            const int count = snprintf(message, sizeof(message),
                "ftruncate64 failed: fd=%d length=%lld winerr=%lu\r\n", fd,
                static_cast<long long>(length), static_cast<unsigned long>(error));
            DWORD written = 0;
            const HANDLE output = GetStdHandle(STD_ERROR_HANDLE);
            if (count > 0 && output && output != INVALID_HANDLE_VALUE)
                WriteFile(output, message, static_cast<DWORD>(count), &written, nullptr);
        }
        return fail(windows_error(error));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int ftruncate(int fd, int64_t length) {
    return ftruncate64(fd, length);
}

int truncate64(const char* path, int64_t length) {
    if (length < 0) return fail(22);
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    const int result = ftruncate64(fd, length);
    const int error = guest_errno;
    close(fd);
    guest_errno = error;
    return result;
}

int truncate(const char* path, int64_t length) {
    return truncate64(path, length);
}

int fsync(int fd) {
    try {
        const auto file = descriptors().get(fd);
        if (!file) return fail(9);
        if (file->kind != NodeKind::handle || GetFileType(file->handle) != FILE_TYPE_DISK) {
            return fail(22);
        }
        std::lock_guard lock(file->io);
        return FlushFileBuffers(file->handle) ? 0 : fail(windows_error(GetLastError()));
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

namespace {

bool console_mode(const FileDescription& file, DWORD& mode) {
    return file.kind == NodeKind::handle && GetConsoleMode(file.handle, &mode);
}

struct termios describe_terminal(DWORD mode, bool input) {
    struct termios value{};
    value.c_cflag = B38400 | CS8 | CREAD | CLOCAL;
    if (input) {
        if (mode & ENABLE_PROCESSED_INPUT) value.c_lflag |= ISIG;
        if (mode & ENABLE_LINE_INPUT) value.c_lflag |= ICANON;
        if (mode & ENABLE_ECHO_INPUT) value.c_lflag |= ECHO;
        value.c_cc[VINTR] = 3;
        value.c_cc[VERASE] = 8;
        value.c_cc[VEOF] = 26;
        value.c_cc[VMIN] = 1;
    } else if (mode & ENABLE_PROCESSED_OUTPUT) {
        value.c_oflag = OPOST;
    }
    return value;
}

} // namespace

int tcgetattr(int fd, struct termios* attributes) {
    static_assert(sizeof(struct termios) == 36 && offsetof(struct termios, c_cc) == 17);
    if (!attributes) return fail(14);
    const auto file = descriptors().get(fd);
    if (!file) return fail(9);
    DWORD mode, count;
    if (!console_mode(*file, mode)) return fail(25);
    *attributes = describe_terminal(mode, GetNumberOfConsoleInputEvents(file->handle, &count) != FALSE);
    return 0;
}

int tcsetattr(int fd, int action, const struct termios* attributes) {
    if (!attributes) return fail(14);
    if (action != TCSANOW && action != TCSADRAIN && action != TCSAFLUSH) return fail(22);
    const auto file = descriptors().get(fd);
    if (!file) return fail(9);
    std::lock_guard lock(file->io);
    DWORD mode, count;
    if (!console_mode(*file, mode)) return fail(25);
    const bool input = GetNumberOfConsoleInputEvents(file->handle, &count) != FALSE;
    const auto original = describe_terminal(mode, input);
    const auto local_changes = input ? ISIG | ICANON | ECHO : 0;
    const auto output_changes = input ? 0 : OPOST;
    if (attributes->c_iflag != original.c_iflag || attributes->c_cflag != original.c_cflag ||
        attributes->c_line != original.c_line ||
        ((attributes->c_lflag ^ original.c_lflag) & ~local_changes) ||
        ((attributes->c_oflag ^ original.c_oflag) & ~output_changes) ||
        std::memcmp(attributes->c_cc, original.c_cc, NCCS) != 0) return fail(95);
    if (input) {
        if ((attributes->c_lflag & ECHO) && !(attributes->c_lflag & ICANON)) return fail(95);
        mode &= ~(ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT);
        if (attributes->c_lflag & ISIG) mode |= ENABLE_PROCESSED_INPUT;
        if (attributes->c_lflag & ICANON) mode |= ENABLE_LINE_INPUT;
        if (attributes->c_lflag & ECHO) mode |= ENABLE_ECHO_INPUT;
    } else {
        mode &= ~ENABLE_PROCESSED_OUTPUT;
        if (attributes->c_oflag & OPOST) mode |= ENABLE_PROCESSED_OUTPUT;
    }
    if (!SetConsoleMode(file->handle, mode)) return fail(windows_error(GetLastError()));
    if (input && action == TCSAFLUSH && !FlushConsoleInputBuffer(file->handle))
        return fail(windows_error(GetLastError()));
    return 0;
}

int tcdrain(int fd) {
    const auto file = descriptors().get(fd);
    if (!file) return fail(9);
    DWORD mode;
    if (!console_mode(*file, mode)) return fail(25);
    return 0;
}

int tcflush(int fd, int queue) {
    if (queue != TCIFLUSH && queue != TCOFLUSH && queue != TCIOFLUSH) return fail(22);
    const auto file = descriptors().get(fd);
    if (!file) return fail(9);
    if (!file->handle || file->handle == INVALID_HANDLE_VALUE) return fail(25);
    const std::lock_guard lock(file->io);
    DCB settings{};
    settings.DCBlength = sizeof(settings);
    if (GetCommState(file->handle, &settings)) {
        DWORD flags = 0;
        if (queue != TCOFLUSH) flags |= PURGE_RXCLEAR;
        if (queue != TCIFLUSH) flags |= PURGE_TXCLEAR;
        return PurgeComm(file->handle, flags) ? 0 : fail(windows_error(GetLastError()));
    }
    DWORD mode, pending;
    if (!console_mode(*file, mode)) return fail(25);
    if (queue != TCIFLUSH || !GetNumberOfConsoleInputEvents(file->handle, &pending)) return fail(95);
    return FlushConsoleInputBuffer(file->handle) ? 0 : fail(windows_error(GetLastError()));
}

int tcsendbreak(int fd, int) {
    const auto file = descriptors().get(fd);
    if (!file) return fail(9);
    if (!file->handle || file->handle == INVALID_HANDLE_VALUE) return fail(25);
    const std::lock_guard lock(file->io);
    DCB settings{};
    settings.DCBlength = sizeof(settings);
    if (!GetCommState(file->handle, &settings)) {
        DWORD mode;
        return fail(console_mode(*file, mode) ? 95 : 25);
    }
    if (!SetCommBreak(file->handle)) return fail(windows_error(GetLastError()));
    Sleep(250);
    return ClearCommBreak(file->handle) ? 0 : fail(windows_error(GetLastError()));
}

int isatty(int fd) {
    try {
        const auto file = descriptors().get(fd);
        if (!file) {
            fail(9);
            return 0;
        }
        DWORD mode;
        if (console_mode(*file, mode)) return 1;
        fail(25);
        return 0;
    } catch (const std::bad_alloc&) {
        fail(12);
        return 0;
    }
}

int fdatasync(int fd) {
    return fsync(fd);
}

int64_t lseek(int fd, int64_t offset, int whence) {
    try {
        auto file = descriptors().get(fd);
        if (!file) return fail(9);
        if (file->kind == NodeKind::ashmem || file->kind == NodeKind::process || file->pipe || file->socket)
            return fail(29);
        if (whence < FILE_BEGIN || whence > FILE_END) return fail(22);
        if (file->kind == NodeKind::snapshot) {
            std::lock_guard lock(file->io);
            int64_t base = 0;
            if (whence == FILE_CURRENT) base = file->position;
            if (whence == FILE_END) base = static_cast<int64_t>(file->snapshot.size());
            if (offset < -base) return fail(22);
            if (offset > (std::numeric_limits<int64_t>::max)() - base) return fail(75);
            file->position = base + offset;
            return file->position;
        }
        if (file->kind != NodeKind::handle) return 0;
        if (GetFileType(file->handle) != FILE_TYPE_DISK) return fail(29);
        std::lock_guard lock(file->io);
        LARGE_INTEGER distance;
        distance.QuadPart = offset;
        LARGE_INTEGER result;
        if (!SetFilePointerEx(file->handle, distance, &result, static_cast<DWORD>(whence))) {
            return fail(windows_error(GetLastError()));
        }
        return result.QuadPart;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int64_t lseek64(int fd, int64_t offset, int whence) {
    return lseek(fd, offset, whence);
}

static std::optional<std::string> disk_link_target(const std::wstring& path) {
    FileDescription file;
    file.handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file.handle == INVALID_HANDLE_VALUE) {
        fail(windows_error(GetLastError()));
        return std::nullopt;
    }
    struct LinkData {
        DWORD tag;
        WORD size, reserved, substitute_offset, substitute_length, print_offset, print_length;
        DWORD flags;
        wchar_t paths[(MAXIMUM_REPARSE_DATA_BUFFER_SIZE - 20) / sizeof(wchar_t)];
    } link{};
    static_assert(offsetof(LinkData, paths) == 20);
    DWORD received = 0;
    if (!DeviceIoControl(file.handle, FSCTL_GET_REPARSE_POINT, nullptr, 0, &link,
                         sizeof(link), &received, nullptr)) {
        const DWORD error = GetLastError();
        fail(error == ERROR_NOT_A_REPARSE_POINT ? 22 : windows_error(error));
        return std::nullopt;
    }
    const auto offset = link.print_length ? link.print_offset : link.substitute_offset;
    const auto length = link.print_length ? link.print_length : link.substitute_length;
    if (link.tag != IO_REPARSE_TAG_SYMLINK || received < 20 ||
        offset % 2 || length % 2 || offset + length > received - 20) {
        fail(22);
        return std::nullopt;
    }
    std::wstring_view target(link.paths + offset / 2, length / 2);
    std::string prefix;
    if (!(link.flags & 1)) {
        if (target.starts_with(LR"(\\?\)") || target.starts_with(LR"(\??\)")) target.remove_prefix(4);
        if (target.size() < 3 || target[1] != L':' || target[2] != L'\\') {
            fail(95);
            return std::nullopt;
        }
        prefix = "/mnt/" + std::string(1, static_cast<char>(target.front()));
        target.remove_prefix(2);
    }
    const int count = static_cast<int>(target.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, target.data(), count,
                                          nullptr, 0, nullptr, nullptr);
    if (!bytes) {
        fail(84);
        return std::nullopt;
    }
    std::string result(bytes, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, target.data(), count,
                             result.data(), bytes, nullptr, nullptr)) {
        fail(84);
        return std::nullopt;
    }
    std::ranges::replace(result, '\\', '/');
    return prefix + result;
}

int64_t readlinkat(int dirfd, const char* path, char* buffer, size_t size) {
    if (!path || !buffer) return fail(14);
    if (size == 0) return fail(22);
    try {
        if (*path == '\0') return fail(2);
        const auto routed = resolve_path(dirfd, path);
        if (!routed) return -1;
        std::optional<std::string> target;
        if (routed->kind == bionic::vfs::PathKind::disk) {
            target = disk_link_target(routed->host);
            if (!target) return -1;
        } else if (routed->kind == bionic::vfs::PathKind::proc) {
            target = bionic::vfs::proc_executable(routed->guest);
            if (!target) return fail(2);
        } else {
            return fail(22);
        }
        if (std::string_view(path).ends_with('/')) return fail(20);
        const auto length = (std::min)(size, target->size());
        std::memcpy(buffer, target->data(), length);
        return static_cast<int64_t>(length);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int64_t readlink(const char* path, char* buffer, size_t size) {
    return readlinkat(AT_FDCWD, path, buffer, size);
}

int fchdir(int fd) {
    try {
        const auto file = descriptors().get(fd);
        if (!file) return fail(9);
        if (!file->directory) return fail(20);
        std::lock_guard lock(cwd_mutex);
        guest_cwd = file->guest_path;
        return 0;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int chdir(const char* path) {
    const int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    const int result = fchdir(fd);
    const int error = guest_errno;
    close(fd);
    guest_errno = error;
    return result;
}

char* getcwd(char* buffer, size_t size) {
    std::lock_guard lock(cwd_mutex);
    const size_t required = guest_cwd.size() + 1;
    if (buffer && size == 0) {
        fail(22);
        return nullptr;
    }
    if (size != 0 && size < required) {
        fail(34);
        return nullptr;
    }
    if (!buffer) {
        buffer = static_cast<char*>(std::malloc(size ? size : required));
        if (!buffer) {
            fail(12);
            return nullptr;
        }
    }
    std::memcpy(buffer, guest_cwd.c_str(), required);
    return buffer;
}
