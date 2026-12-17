#include "libc/iconv.h"
#include "libc/langinfo.h"
#include "libc/fcntl.h"
#include "libc/dirent.h"
#include "libc/ifaddrs.h"
#include "libc/linux/ashmem.h"
#include "libc/malloc.h"
#include "libc/netdb.h"
#include "libc/net/if.h"
#include "libc/poll.h"
#include "libc/resolv.h"
#include "libc/sched.h"
#include "libc/search.h"
#include "libc/sys/sendfile.h"
#include "libc/sys/eventfd.h"
#include "libc/sys/capability.h"
#include "libc/sys/epoll.h"
#include "libc/sys/file.h"
#include "libc/sys/ioctl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/sys/random.h"
#include "libc/sys/resource.h"
#include "libc/sys/stat.h"
#include "libc/sys/statfs.h"
#include "libc/sys/statvfs.h"
#include "libc/sys/mman.h"
#include "libc/sys/prctl.h"
#include "libc/sys/pidfd.h"
#include "libc/sys/wait.h"
#include "libc/sys/mount.h"
#include "libc/sys/sysinfo.h"
#include "libc/sys/timerfd.h"
#include "libc/sys/inotify.h"
#include "libc/termios.h"
#include "libc/sys/select.h"
#include "libc/android/fdsan.h"
#include "libc/fnmatch.h"
#include "libc/mntent.h"
#include "libc/stdio_ext.h"
#include "libc/grp.h"
#include "libc/pwd.h"
#include "libc/arpa/inet.h"
#include "libc/fts.h"
#include "libc/sys/xattr.h"
#include "libc/ftw.h"
#include "libc/pwd.h"
#include "libc/signal.h"
#include "libc/sys/socket.h"
#include "libc/unistd.h"
#include "winand/guest_syscall.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <source_location>
#include <string>
#include <string_view>
#include <atomic>
#include <thread>
#include <vector>
#include "libc/errno.h"

bool run_fixed_record_socket_test();

namespace {

void require(bool success, std::source_location location = std::source_location::current()) {
    if (success) return;
    std::fprintf(stderr, "%s:%u: check failed (Win32=%lu)\n", location.file_name(), location.line(), GetLastError());
    std::exit(EXIT_FAILURE);
}

void duplicated_disk_descriptors_share_the_file_offset() {
    // Arrange
    wchar_t executable[32768];
    const DWORD length = GetModuleFileNameW(nullptr, executable, 32768);
    require(length > 3 && length < 32768 && executable[1] == L':');
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, executable, length, nullptr, 0,
                                          nullptr, nullptr);
    require(bytes > 3);
    std::string host(bytes, '\0');
    require(WideCharToMultiByte(CP_UTF8, 0, executable, length, host.data(), bytes,
                                nullptr, nullptr) == bytes);
    std::string guest = "/mnt/" + host.substr(0, 1) + host.substr(2);
    for (auto& ch : guest) if (ch == '\\') ch = '/';
    const int fd = open(guest.c_str(), O_RDONLY);
    require(fd >= 3);
    const int duplicate = dup(fd);
    require(duplicate >= 3 && duplicate != fd);
    char first = 0;
    char second = 0;

    // Act
    const auto first_size = read(fd, &first, 1);
    const int closed = close(fd);
    const auto second_size = read(duplicate, &second, 1);

    // Assert
    require(first_size == 1 && first == 'M');
    require(closed == 0 && second_size == 1 && second == 'Z');
    require(close(duplicate) == 0);
}

void null_device_discards_writes_and_returns_eof() {
    // Arrange
    const int fd = open("/dev/null", O_RDWR);
    require(fd >= 3);
    char byte = 'x';

    // Act
    const auto written = write(fd, &byte, 1);
    const auto received = read(fd, &byte, 1);

    // Assert
    require(written == 1 && received == 0 && byte == 'x');
    require(close(fd) == 0);
}

void random_devices_fill_requested_buffers() {
    // Arrange
    const int fd = open("/dev/urandom", O_RDONLY);
    require(fd >= 3);
    unsigned char bytes[32] = {};

    // Act
    const auto received = read(fd, bytes, sizeof(bytes));

    // Assert
    require(received == sizeof(bytes));
    require(close(fd) == 0);
}

void binder_devices_are_visible_to_access_checks() {
    for (const char* path : {"/dev/binder", "/dev/hwbinder", "/dev/vndbinder"}) {
        struct stat info{};
        require(access(path, R_OK) == 0);
        require(stat(path, &info) == 0 && S_ISCHR(info.st_mode) && (info.st_mode & 0444) == 0444);
    }
}

void proc_maps_describes_committed_memory() {
    // Arrange
    const auto path = "/proc/" + std::to_string(GetCurrentProcessId()) + "/maps";
    const int fd = open(path.c_str(), O_RDONLY);
    require(fd >= 3);
    char line[256] = {};

    // Act
    const auto size = read(fd, line, sizeof(line) - 1);
    unsigned long long start = 0;
    unsigned long long end = 0;
    char permissions[5] = {};
    const int fields = sscanf_s(line, "%llx-%llx %4s", &start, &end, permissions, 5u);

    // Assert
    require(size > 0 && fields == 3 && start < end && permissions[3] != '\0');
    require(close(fd) == 0);
}

void proc_cmdline_ends_with_nul() {
    // Arrange
    const int fd = open("/proc/self/cmdline", O_RDONLY);
    require(fd >= 3);
    char byte = 'x';

    // Act
    const auto offset = lseek(fd, -1, FILE_END);
    const auto received = read(fd, &byte, 1);
    const auto eof = read(fd, &byte, 1);

    // Assert
    require(offset > 0 && received == 1 && byte == '\0' && eof == 0);
    require(close(fd) == 0);
}

void proc_cmdline_includes_selected_art_gc_mode() {
    std::array<char, 32768> previous{};
    const DWORD previous_size = GetEnvironmentVariableA(
        "WINAND_ART_GC_MODE", previous.data(), static_cast<DWORD>(previous.size()));
    const bool had_previous = previous_size != 0 && previous_size < previous.size();
    require(SetEnvironmentVariableA("WINAND_ART_GC_MODE", "CMC") != FALSE);

    const int fd = open("/proc/self/cmdline", O_RDONLY);
    require(fd >= 3);
    std::string contents;
    char buffer[512]{};
    for (;;) {
        const auto received = read(fd, buffer, sizeof(buffer));
        if (received <= 0) {
            require(received == 0);
            break;
        }
        contents.append(buffer, static_cast<std::size_t>(received));
    }
    require(close(fd) == 0);

    std::string expected("-Xgc:CMC", 8);
    expected.push_back('\0');
    require(contents.find(expected) != std::string::npos);

    if (had_previous) {
        previous[previous_size] = '\0';
        require(SetEnvironmentVariableA("WINAND_ART_GC_MODE", previous.data()) != FALSE);
    } else {
        require(SetEnvironmentVariableA("WINAND_ART_GC_MODE", nullptr) != FALSE);
    }
}

void proc_exe_readlink_writes_only_target_bytes() {
    // Arrange
    char target[] = "????????";

    // Act
    const auto length = readlink("/proc/self/exe", target, 5);

    // Assert
    require(length == 5 && std::string(target) == "/mnt/???");
}

void fcntl_duplicates_at_lowest_requested_slot() {
    // Arrange
    const int fd = open("/dev/null", O_RDWR | O_CLOEXEC);
    require(fd >= 3 && fd < 100);

    // Act
    const int first = fcntl(fd, F_DUPFD, 100);
    const int second = fcntl(fd, F_DUPFD_CLOEXEC, 100);
    const int original_flags = fcntl(fd, F_GETFD);
    const int first_flags = fcntl(first, F_GETFD);
    const int second_flags = fcntl(second, F_GETFD);
    const int set_flags = fcntl(first, F_SETFD, FD_CLOEXEC);

    // Assert
    require(first == 100 && second == 101);
    require(original_flags == FD_CLOEXEC && first_flags == 0 && second_flags == FD_CLOEXEC);
    require(set_flags == 0 && fcntl(first, F_GETFD) == FD_CLOEXEC);
    require(fcntl(first, F_GETFL) == O_RDWR);
    require(close(second) == 0 && close(first) == 0 && close(fd) == 0);
}

void dup3_replaces_destination_and_sets_its_flag() {
    // Arrange
    const int source = open("/dev/null", O_RDONLY);
    const int target = open("/dev/null", O_WRONLY);
    require(source >= 3 && target >= 3 && source != target);

    // Act
    const int duplicate = dup3(source, target, O_CLOEXEC);
    const int identical = dup3(source, source, 0);

    // Assert
    require(duplicate == target && identical == -1);
    require(fcntl(target, F_GETFD) == FD_CLOEXEC && fcntl(source, F_GETFD) == 0);
    require(fcntl(target, F_GETFL) == O_RDONLY);
    require(close(target) == 0 && close(source) == 0);
}

void guest_descriptor_syscalls_dispatch_to_the_guest_table() {
    const auto bionic = GetModuleHandleW(L"libbionic-win.dll");
    using Syscall = int64_t (BIONIC_CALL *)(int64_t, ...);
    const auto syscall = reinterpret_cast<Syscall>(GetProcAddress(
        bionic, "syscall"));
    require(syscall != nullptr);
    const int source = open("/dev/null", O_RDONLY | O_CLOEXEC);
    require(source >= 3);

    const auto duplicate = static_cast<int>(syscall(32, source));
    require(duplicate >= 3 && duplicate != source && fcntl(duplicate, F_GETFD) == 0);
    require(syscall(33, source, duplicate) == duplicate && fcntl(duplicate, F_GETFD) == 0);
    require(syscall(292, source, duplicate, O_CLOEXEC) == duplicate);
    require(fcntl(duplicate, F_GETFD) == FD_CLOEXEC);
    require(syscall(32, -1) == -1 && errno == EBADF);
    require(close(duplicate) == 0 && close(source) == 0);
}

void BIONIC_CALL capture_heap_entry(uintptr_t address, size_t size, void* context) {
    auto* values = static_cast<uintptr_t*>(context);
    values[0] = address;
    values[1] = size;
}

static int BIONIC_CALL compare_tree_keys(const void* left, const void* right) {
    const auto a = *static_cast<const int*>(left);
    const auto b = *static_cast<const int*>(right);
    return (a > b) - (a < b);
}

static void BIONIC_CALL clear_tree_key(void* key) {
    *static_cast<int*>(key) = 0;
}

static void guest_search_tree_preserves_keys_and_deletes_root() {
    int keys[] = {4, 2, 8, 6, 7, 4};
    void* root = nullptr;
    for (auto& key : keys) require(tsearch(&key, &root, compare_tree_keys));
    require(*static_cast<const void**>(tfind(&keys[5], &root, compare_tree_keys)) == &keys[0]);
    tdelete(&keys[0], &root, compare_tree_keys);
    require(!tfind(&keys[0], &root, compare_tree_keys));
    for (int index = 1; index < 5; ++index) require(tfind(&keys[index], &root, compare_tree_keys));
    tdestroy(root, clear_tree_key);
    require(keys[0] == 4 && keys[5] == 4);
    for (int index = 1; index < 5; ++index) require(keys[index] == 0);
}

void guest_malloc_iterate_reports_live_allocations() {
    auto* pointer = memalign(64, 123);
    require(pointer);
    const auto address = reinterpret_cast<uintptr_t>(pointer);
    uintptr_t values[2]{};
    malloc_disable();
    const int status = malloc_iterate(address, 1, capture_heap_entry, values);
    malloc_enable();
    require(status == 0 && values[0] == address && values[1] == malloc_usable_size(pointer));
    require(malloc_backtrace(pointer, nullptr, 0) == 0);
    bionic_free(pointer);
    values[0] = 0;
    require(malloc_iterate(address, 1, capture_heap_entry, values) == 0 && values[0] == 0);
}

static void guest_malloc_info_writes_allocator_statistics() {
    char output[256]{};
    auto* stream = fmemopen(output, sizeof(output), "w");
    require(stream);
    auto* block = bionic_malloc(32);
    require(block);
    const auto expected = "<allocated>" + std::to_string(mallinfo().uordblks) + "</allocated>";
    require(malloc_info(1, stream) == -1 && errno == 22);
    require(malloc_info(0, stream) == 0 && bionic_fclose(stream) == 0);
    bionic_free(block);
    require(std::string_view(output).starts_with("<malloc version=\"winand-1\">"));
    require(std::string_view(output).find(expected) != std::string_view::npos);
}

static void guest_fmemopen_reads_and_appends_in_caller_buffer() {
    char storage[8] = "ab";
    auto* stream = fmemopen(storage, sizeof(storage), "a+");
    require(stream && bionic_ftell(stream) == 2);
    require(bionic_fileno(stream) == -1 && errno == 9);
    require(bionic_fseek(stream, 0, SEEK_SET) == 0);
    require(bionic_fwrite("cd", 1, 2, stream) == 2);
    require(bionic_fseek(stream, 0, SEEK_SET) == 0);
    char output[8]{};
    require(bionic_fread(output, 1, sizeof(output), stream) == 4);
    require(std::string_view(output) == "abcd");
    require(bionic_fclose(stream) == 0 && std::string_view(storage) == "abcd");
}

void raw_guest_readlink_syscalls_use_the_guest_executable_path() {
    char expected[1024]{}, direct[1024]{}, relative[1024]{};
    const auto length = readlink("/proc/self/exe", expected, sizeof(expected));
    require(length > 0);
    const auto path = reinterpret_cast<uintptr_t>("/proc/self/exe");
    require(winand_guest_raw_syscall(89, path, reinterpret_cast<uintptr_t>(direct),
                                   sizeof(direct), 0, 0, 0) == length);
    require(winand_guest_raw_syscall(267, AT_FDCWD, path, reinterpret_cast<uintptr_t>(relative),
                                   sizeof(relative), 0, 0) == length);
    require(std::string_view(direct, length) == std::string_view(expected, length));
    require(std::string_view(relative, length) == std::string_view(expected, length));
}

void raw_guest_syscalls_return_negative_errno_without_changing_libc_errno() {
    const int source = open("/dev/null", O_RDONLY);
    require(source >= 3);
    errno = EINVAL;
    const auto duplicate = winand_guest_raw_syscall(32, source, 0, 0, 0, 0, 0);
    require(duplicate >= 3 && duplicate != source && errno == EINVAL);
    require(winand_guest_raw_syscall(32, UINTPTR_MAX, 0, 0, 0, 0, 0) == -EBADF);
    require(errno == EINVAL);
    constexpr int linux_enosys = 38;
    require(winand_guest_raw_syscall(INT64_MAX, 0, 0, 0, 0, 0, 0) == -linux_enosys);
    require(errno == EINVAL);
    require(close(static_cast<int>(duplicate)) == 0 && close(source) == 0);
}

void stat_reports_same_identity_by_path_and_descriptor() {
    // Arrange
    const int executable = open("/proc/self/exe", O_RDONLY);
    require(executable >= 3);
    struct stat by_path{};
    struct stat by_descriptor{};
    struct stat64 by_empty_path{};
    struct stat link{};

    // Act
    const int path_status = stat("/proc/self/exe", &by_path);
    const int fd_status = fstat(executable, &by_descriptor);
    const int empty_status = fstatat64(executable, "", &by_empty_path, AT_EMPTY_PATH);
    const int link_status = lstat("/proc/self/exe", &link);

    // Assert
    require(path_status == 0 && fd_status == 0 && empty_status == 0 && link_status == 0);
    require(S_ISREG(by_path.st_mode) && by_path.st_size > 0);
    require(by_path.st_ino == by_descriptor.st_ino && by_path.st_dev == by_descriptor.st_dev);
    require(by_path.st_size == by_empty_path.st_size && S_ISLNK(link.st_mode));
    require(close(executable) == 0);
}

void fstatat_resolves_relative_path_against_directory() {
    // Arrange
    char target[32768];
    const auto length = readlink("/proc/self/exe", target, sizeof(target));
    require(length > 0 && length < static_cast<int64_t>(sizeof(target)));
    const std::string path(target, static_cast<size_t>(length));
    const auto slash = path.rfind('/');
    const int directory = open(path.substr(0, slash).c_str(), O_RDONLY | O_DIRECTORY);
    require(directory >= 3);
    struct stat relative{};
    struct stat absolute{};

    // Act
    const int relative_status = fstatat(directory, path.c_str() + slash + 1, &relative, 0);
    const int absolute_status = fstatat(-1, path.c_str(), &absolute, 0);

    // Assert
    require(relative_status == 0 && absolute_status == 0);
    require(relative.st_ino == absolute.st_ino && relative.st_size == absolute.st_size);
    require(close(directory) == 0);
}

std::string create_test_directory() {
    wchar_t temp[MAX_PATH];
    const DWORD temp_length = GetModuleFileNameW(nullptr, temp, MAX_PATH);
    require(temp_length > 0 && temp_length < MAX_PATH);
    auto* separator = std::wcsrchr(temp, L'\\');
    require(separator != nullptr);
    *separator = L'\0';
    wchar_t reserved[MAX_PATH];
    require(GetTempFileNameW(temp, L"WAT", 0, reserved) != 0);
    char utf8[MAX_PATH * 4];
    require(WideCharToMultiByte(CP_UTF8, 0, reserved, -1, utf8, sizeof(utf8), nullptr, nullptr) > 0);
    require(utf8[1] == ':');
    std::string directory_path = std::string("/mnt/") + utf8[0] + (utf8 + 2);
    for (auto& ch : directory_path) if (ch == '\\') ch = '/';
    require(DeleteFileW(reserved));
    require(mkdir(directory_path.c_str(), 0700) == 0);
    return directory_path;
}

void vfs_mutations_preserve_open_file_after_unlink() {
    // Arrange
    const auto directory_path = create_test_directory();
    const int directory = open(directory_path.c_str(), O_RDONLY | O_DIRECTORY);
    require(directory >= 3);
    const int fd = openat(directory, "original", O_RDWR | O_CREAT | O_EXCL, 0600);
    require(fd >= 3);
    require(write(fd, "x", 1) == 1);

    // Act
    const int renamed = renameat(directory, "original", directory, "moved");
    require(renamed == 0);
    struct stat info{};
    const int renamed_status = fstatat(directory, "moved", &info, 0);
    require(renamed_status == 0);
    const int unlinked = unlinkat(directory, "moved", 0);
    const int missing = fstatat(directory, "moved", &info, 0);
    const auto offset = lseek(fd, 0, FILE_BEGIN);
    char byte = 0;
    const auto count = read(fd, &byte, 1);

    // Assert
    require(renamed == 0 && renamed_status == 0 && info.st_size == 1);
    require(unlinked == 0 && missing == -1 && offset == 0 && count == 1 && byte == 'x');
    require(close(fd) == 0 && close(directory) == 0);
    require(rmdir(directory_path.c_str()) == 0);
}

void guest_hard_links_share_identity_and_flock_follows_duplicates() {
    // Arrange
    const auto path = create_test_directory();
    const int directory = open(path.c_str(), O_RDONLY | O_DIRECTORY);
    require(directory >= 3);
    const int source = openat(directory, "source", O_RDWR | O_CREAT | O_EXCL, 0600);
    require(source >= 3 && write(source, "x", 1) == 1);
    require(linkat(directory, "source", directory, "alias", 0) == 0);
    const int duplicate = dup(source);
    const int alias = openat(directory, "alias", O_RDWR);
    require(duplicate >= 3 && alias >= 3);

    // Act
    const int first = flock(source, LOCK_EX);
    const int conflict = flock(alias, LOCK_EX | LOCK_NB);
    const int conflict_error = errno;
    const int released = flock(duplicate, LOCK_UN);
    const int acquired = flock(alias, LOCK_EX | LOCK_NB);
    require(flock(alias, LOCK_UN) == 0);
    struct stat a{}, b{};
    require(fstat(source, &a) == 0 && fstat(alias, &b) == 0);

    // Assert
    require(first == 0 && conflict == -1 && conflict_error == 11 && released == 0 && acquired == 0);
    require(a.st_ino == b.st_ino && a.st_nlink == 2);
    require(close(duplicate) == 0 && close(source) == 0 && close(alias) == 0);
    require(unlinkat(directory, "source", 0) == 0 && unlinkat(directory, "alias", 0) == 0);
    require(close(directory) == 0 && rmdir(path.c_str()) == 0);
}

void pathconf_reports_vfs_limits_and_distinguishes_indeterminate_values() {
    // Arrange
    const int fd = open("/proc/self/maps", O_RDONLY);
    require(fd >= 3);
    constexpr int sentinel = 16;
    errno = sentinel;

    // Act
    const auto limit = pathconf("/proc/self/maps", _PC_PATH_MAX);
    const auto name = fpathconf(fd, _PC_NAME_MAX);
    const auto unset = fpathconf(fd, _PC_SYMLINK_MAX);
    const int preserved = errno;
    const auto invalid = fpathconf(fd, -1);
    const int error = errno;

    // Assert
    require(limit == 4096 && name > 0 && unset == -1 && preserved == sentinel);
    require(invalid == -1 && error == 22 && close(fd) == 0);
}

void temporary_vfs_entries_preserve_suffix_and_are_canonicalized() {
    // Arrange
    const auto root = create_test_directory();
    auto directory = root + "/tmp-XXXXXX";
    require(mkdtemp(directory.data()) == directory.data());
    auto file = directory + "/./entry-XXXXXX.log";
    auto invalid = directory + "/bad-XXXXX.log";

    // Act
    const int fd = mkostemps(file.data(), 4, O_CLOEXEC);
    require(fd >= 3);
    const int fd_flags = fcntl(fd, F_GETFD);
    const int rejected = mkostemps(invalid.data(), 4, 0);
    const int error = errno;
    char* canonical = realpath(file.c_str(), nullptr);

    // Assert
    require(fd_flags == FD_CLOEXEC && rejected == -1 && error == 22);
    require(file.ends_with(".log") && file.find("XXXXXX") == file.npos);
    require(canonical && std::string_view(canonical).starts_with(directory + "/entry-"));
    bionic_free(canonical);
    require(close(fd) == 0 && bionic_remove(file.c_str()) == 0);
    require(bionic_remove(directory.c_str()) == 0 && bionic_remove(root.c_str()) == 0);
}

void numeric_address_lookup_uses_android_ipv6_layout() {
    // Arrange
    bionic_addrinfo hints{};
    hints.ai_family = BIONIC_AF_INET6;
    hints.ai_socktype = BIONIC_SOCK_STREAM;
    hints.ai_flags = BIONIC_AI_NUMERICHOST;
    bionic_addrinfo* addresses = nullptr;

    // Act
    const int status = bionic_getaddrinfo("::1", "443", &hints, &addresses);

    // Assert
    require(status == 0 && addresses && addresses->ai_family == BIONIC_AF_INET6);
    require(addresses->ai_addr && addresses->ai_addr->sa_family == BIONIC_AF_INET6);
    require(addresses->ai_addrlen == 28 && addresses->ai_socktype == BIONIC_SOCK_STREAM);
    bionic_freeaddrinfo(addresses);
}

void interface_addresses_use_android_socket_families() {
    // Arrange
    bionic_ifaddrs* addresses = nullptr;

    // Act
    const int status = bionic_getifaddrs(&addresses);
    const int invalid_status = bionic_getifaddrs(nullptr);
    const int invalid_error = errno;

    // Assert
    require(status == 0);
    require(invalid_status == -1 && invalid_error == 14);
    for (const auto* address = addresses; address; address = address->ifa_next) {
        require(address->ifa_name && address->ifa_name[0]);
        require(address->ifa_addr && address->ifa_netmask);
        const auto family = address->ifa_addr->sa_family;
        require(family == BIONIC_AF_INET || family == BIONIC_AF_INET6);
        require(address->ifa_netmask->sa_family == family);
    }
    bionic_freeifaddrs(addresses);
}

void resolver_builds_queries_and_rejects_small_buffers() {
    // Arrange
    unsigned char packet[64];
    std::memset(packet, 0xa5, sizeof(packet));

    // Act
    const int length = res_mkquery(0, "www.example.com.", 1, 1, nullptr, 0, nullptr,
                                  packet, sizeof(packet));

    // Assert
    constexpr unsigned char question[] = {
        3, 'w', 'w', 'w', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e',
        3, 'c', 'o', 'm', 0, 0, 1, 0, 1
    };
    require(length == 33 && packet[2] == 1 && packet[4] == 0 && packet[5] == 1);
    require(std::memcmp(packet + 12, question, sizeof(question)) == 0);

    unsigned char inverse[32]{};
    constexpr unsigned char address[]{192, 0, 2, 1};
    const int inverse_length = res_mkquery(1, nullptr, 1, 1, address, sizeof(address),
        nullptr, inverse, sizeof(inverse));
    require(inverse_length == 27 && inverse[2] == 8 && inverse[6] == 0 && inverse[7] == 1);
    require(inverse[21] == 0 && inverse[22] == 4 &&
            std::memcmp(inverse + 23, address, sizeof(address)) == 0);

    unsigned char short_buffer[8];
    std::memset(short_buffer, 0xa5, sizeof(short_buffer));
    errno = 0;
    require(res_mkquery(0, "example.com", 1, 1, nullptr, 0, nullptr,
        short_buffer, sizeof(short_buffer)) == -1 && errno == 90);
    constexpr unsigned char unchanged[sizeof(short_buffer)]{0xa5, 0xa5, 0xa5, 0xa5,
        0xa5, 0xa5, 0xa5, 0xa5};
    require(std::memcmp(short_buffer, unchanged, sizeof(short_buffer)) == 0);
}

void ancillary_headers_reject_truncated_and_overflowing_lengths() {
    // Arrange
    bionic_cmsghdr headers[2]{{sizeof(bionic_cmsghdr), 1, 1}, {sizeof(bionic_cmsghdr), 1, 2}};
    bionic_msghdr message{};
    message.msg_control = headers;
    message.msg_controllen = sizeof(headers);

    // Act
    const auto* next = __cmsg_nxthdr(&message, headers);
    const auto* end = __cmsg_nxthdr(&message, headers + 1);
    headers[0].cmsg_len = SIZE_MAX;
    const auto* overflow = __cmsg_nxthdr(&message, headers);

    // Assert
    require(next == headers + 1 && !end && !overflow);
}

void terminal_query_distinguishes_virtual_devices_from_invalid_fds() {
    // Arrange
    const int fd = open("/dev/null", O_RDONLY);
    require(fd >= 3);

    // Act
    const int device = isatty(fd);
    const int device_error = errno;
    require(close(fd) == 0);
    const int invalid = isatty(fd);
    const int invalid_error = errno;

    // Assert
    require(device == 0 && device_error == 25);
    require(invalid == 0 && invalid_error == 9);
}

void fdopen_preserves_offset_and_applies_append_to_duplicates() {
    // Arrange
    const auto directory = create_test_directory();
    const auto filename = directory + "/fdopen";
    const int fd = open(filename.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    require(fd >= 3 && write(fd, "ab", 2) == 2 && lseek(fd, 1, SEEK_SET) == 1);
    const int duplicate = dup(fd);
    require(duplicate >= 3);

    // Act
    auto* stream = bionic_fdopen(fd, "ae");
    require(stream != nullptr);
    const auto position = bionic_ftell(stream);
    const int descriptor_flags = fcntl(fd, F_GETFD);
    const int shared_flags = fcntl(duplicate, F_GETFL);
    const auto written = bionic_fwrite("c", 1, 1, stream);
    const auto unreadable = bionic_fgetc(stream);
    const int closed = bionic_fclose(stream);
    char contents[3]{};
    const auto read_count = pread(duplicate, contents, sizeof(contents), 0);

    // Assert
    require(position == 1 && descriptor_flags == FD_CLOEXEC && (shared_flags & O_APPEND));
    require(written == 1 && unreadable == EOF && closed == 0 && fcntl(fd, F_GETFD) == -1);
    require(read_count == 3 && std::string_view(contents, 3) == "abc");
    require(close(duplicate) == 0 && unlink(filename.c_str()) == 0);
    require(rmdir(directory.c_str()) == 0);
}

void dynamic_line_reads_preserve_binary_data_and_grow() {
    // Arrange
    const auto directory = create_test_directory();
    const auto filename = directory + "/lines";
    auto* stream = bionic_fopen(filename.c_str(), "w+");
    require(stream != nullptr);
    std::string contents(300, 'a');
    contents[4] = '\0';
    contents += "|tail";
    require(bionic_fwrite(contents.data(), 1, contents.size(), stream) == contents.size());
    require(bionic_fseek(stream, 0, SEEK_SET) == 0);
    size_t capacity = 8;
    auto* line = static_cast<char*>(bionic_malloc(capacity));
    require(line != nullptr);

    // Act
    const auto first = getdelim(&line, &capacity, '|', stream);
    const bool preserved = first == 301 && capacity >= 302 && line[301] == '\0' &&
        std::string_view(line, 301) == std::string_view(contents).substr(0, 301);
    const auto last = getline(&line, &capacity, stream);
    const bool tail = last == 4 && std::string_view(line) == "tail";
    const auto exhausted = getline(&line, &capacity, stream);

    // Assert
    require(preserved && tail && exhausted == -1 && bionic_feof(stream));
    bionic_free(line);
    require(bionic_fclose(stream) == 0);
    require(unlink(filename.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

void guest_wide_streams_round_trip_supplementary_characters() {
    // Arrange
    const auto directory = create_test_directory();
    const auto path = directory + "/wide";
    auto* stream = bionic_fopen(path.c_str(), "w+");
    require(stream != nullptr);
    constexpr uint32_t face = 0x1f600;

    // Act
    const auto output = bionic_fputwc(face, stream);
    const auto encoded_size = bionic_ftell(stream);
    require(bionic_fseek(stream, 0, SEEK_SET) == 0);
    const auto input = bionic_fgetwc(stream);
    const auto pushed = bionic_ungetwc(face, stream);
    const auto position = bionic_ftell(stream);
    const auto reread = bionic_fgetwc(stream);
    const bool reached_end = bionic_fgetwc(stream) == UINT32_MAX && bionic_feof(stream);
    require(bionic_fseek(stream, 0, SEEK_CUR) == 0);
    const int32_t suffix[] = {'x', '\n', 0};
    const int appended = bionic_fputws(suffix, stream);
    require(bionic_fseek(stream, 4, SEEK_SET) == 0);
    int32_t line[3]{};
    const auto* read_line = bionic_fgetws(line, 3, stream);

    // Assert
    require(output == face && input == face && pushed == face && reread == face);
    require(encoded_size == 4 && position == 0 && reached_end);
    require(appended == 0 && read_line == line && line[0] == 'x' && line[1] == '\n' && !line[2]);
    require(bionic_fclose(stream) == 0);
    require(unlink(path.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

void guest_stream_line_reads_and_pushback_share_position() {
    // Arrange
    auto* stream = bionic_fopen("/proc/self/cmdline", "r");
    require(stream != nullptr);
    const int original = bionic_fgetc(stream);
    require(original != EOF);

    // Act
    const int pushed = bionic_ungetc('x', stream);
    const auto position = bionic_ftell(stream);
    char line[2]{};
    const auto* result = bionic_fgets(line, sizeof(line), stream);
    const auto next = bionic_ftell(stream);
    require(bionic_ungetc('y', stream) == 'y');
    const int seek = bionic_fseek(stream, 0, SEEK_CUR);
    const int actual = bionic_fgetc(stream);

    // Assert
    require(pushed == 'x' && position == 0 && result == line && std::string_view(line) == "x");
    require(next == 1 && seek == 0 && actual == original);
    require(bionic_fclose(stream) == 0);
}

void fortified_io_uses_guest_streams_and_positioned_io() {
    // Arrange
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    using Write = int64_t (BIONIC_CALL *)(int, const void*, size_t, int64_t, size_t);
    using Read = size_t (BIONIC_CALL *)(void*, size_t, size_t, bionic_stream*, size_t);
    const auto checked_write = reinterpret_cast<Write>(GetProcAddress(module, "__pwrite64_chk"));
    const auto checked_read = reinterpret_cast<Read>(GetProcAddress(module, "__fread_chk"));
    require(checked_write && checked_read);
    const auto directory = create_test_directory();
    const auto filename = directory + "/fortified";
    auto* stream = bionic_fopen(filename.c_str(), "w+");
    require(stream != nullptr);
    char data[2]{};

    // Act
    const auto written = checked_write(bionic_fileno(stream), "xy", 2, 0, 2);
    const auto position = bionic_ftell(stream);
    const auto received = checked_read(data, 1, sizeof(data), stream, sizeof(data));

    // Assert
    require(written == 2 && position == 0 && received == 2 && std::string_view(data, 2) == "xy");
    require(bionic_fclose(stream) == 0);
    require(unlink(filename.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

void guest_stream_reads_partial_items_and_seek_clears_eof() {
    // Arrange
    const auto path = create_test_directory();
    const auto filename = path + "/stream";
    auto* stream = bionic_fopen(filename.c_str(), "w+b");
    require(stream != nullptr && bionic_fwrite("abc", 1, 3, stream) == 3);
    require(bionic_fseek(stream, 0, SEEK_SET) == 0);
    const int fd = bionic_fileno(stream);
    char buffer[4]{};

    // Act
    const auto items = bionic_fread(buffer, 2, 2, stream);
    const int eof = bionic_feof(stream);
    const auto position = bionic_ftell(stream);
    const int seek = bionic_fseek(stream, -1, SEEK_END);
    const int cleared = bionic_feof(stream);
    const int byte = bionic_fgetc(stream);
    const int closed = bionic_fclose(stream);

    // Assert
    require(items == 1 && std::string_view(buffer) == "abc" && eof && position == 3);
    require(seek == 0 && !cleared && byte == 'c' && closed == 0);
    require(fcntl(fd, F_GETFD) == -1);
    require(unlink(filename.c_str()) == 0 && rmdir(path.c_str()) == 0);
}

void nofollow_rejects_proc_links_and_accepts_regular_entries() {
    // Arrange
    const int proc = open("/proc", O_DIRECTORY);
    require(proc >= 3);
    const auto path = create_test_directory();
    const auto filename = path + "/entry";
    const int file = creat(filename.c_str(), 0600);
    require(file >= 3 && write(file, "x", 1) == 1 && close(file) == 0);

    // Act
    const int self_link = openat(proc, "self", O_DIRECTORY | O_NOFOLLOW);
    const int self_error = errno;
    const int exe_link = openat(proc, "self/exe", O_RDONLY | O_NOFOLLOW);
    const int exe_error = errno;
    const int snapshot = openat(proc, "self/cmdline", O_RDONLY | O_NOFOLLOW);
    const int truncated = open(filename.c_str(), O_WRONLY | O_TRUNC | O_NOFOLLOW);
    struct stat info{};
    const int status = truncated >= 0 ? fstat(truncated, &info) : -1;

    // Assert
    require(self_link == -1 && self_error == 40 && exe_link == -1 && exe_error == 40);
    require(snapshot >= 3 && truncated >= 3 && status == 0 && info.st_size == 0);
    require(close(proc) == 0 && close(snapshot) == 0 && close(truncated) == 0);
    require(unlink(filename.c_str()) == 0 && rmdir(path.c_str()) == 0);
}

void large_file_open_variants_share_the_vfs_and_truncate() {
    // Arrange
    const auto path = create_test_directory();
    const auto filename = path + "/entry";
    const int directory = open64(path.c_str(), O_RDONLY | O_DIRECTORY);
    require(directory >= 3);
    const int writer = creat64(filename.c_str(), 0600);
    require(writer >= 3 && write(writer, "x", 1) == 1 && close(writer) == 0);

    // Act
    const int reader = openat64(directory, "entry", O_RDONLY);
    require(reader >= 3);
    char byte = 0;
    const auto count = read(reader, &byte, 1);
    const int truncated = creat(filename.c_str(), 0600);
    require(truncated >= 3);
    struct stat info{};
    const int status = fstatat(directory, "entry", &info, 0);

    // Assert
    require(count == 1 && byte == 'x' && status == 0 && info.st_size == 0);
    require(close(truncated) == 0 && close(reader) == 0);
    require(unlinkat(directory, "entry", 0) == 0 && close(directory) == 0);
    require(rmdir(path.c_str()) == 0);
}

void directory_relative_rename_noreplace_preserves_existing_entry() {
    // Arrange
    const auto path = create_test_directory();
    const int directory = open(path.c_str(), O_RDONLY | O_DIRECTORY);
    require(directory >= 3);
    const int source = openat(directory, "source", O_WRONLY | O_CREAT | O_EXCL, 0600);
    const int target = openat(directory, "target", O_WRONLY | O_CREAT | O_EXCL, 0600);
    require(source >= 3 && target >= 3);
    require(write(target, "x", 1) == 1);
    require(close(source) == 0 && close(target) == 0);

    // Act
    const int collision = renameat2(directory, "source", directory, "target", RENAME_NOREPLACE);
    const int collision_error = errno;
    const int moved = renameat2(directory, "source", directory, "new", RENAME_NOREPLACE);
    struct stat target_info{};
    const int target_status = fstatat(directory, "target", &target_info, 0);

    // Assert
    require(collision == -1 && collision_error == EEXIST);
    require(moved == 0 && target_status == 0 && target_info.st_size == 1);
    require(unlinkat(directory, "new", 0) == 0 && unlinkat(directory, "target", 0) == 0);
    require(close(directory) == 0 && rmdir(path.c_str()) == 0);
}

void positioned_io_and_truncation_preserve_shared_offset() {
    // Arrange
    const auto directory = create_test_directory();
    const auto path = directory + "/positioned";
    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    require(fd >= 3 && write(fd, "abc", 3) == 3);
    const int duplicate = dup(fd);
    require(duplicate >= 3);
    char first = 0;
    char replaced = 0;
    struct stat info{};

    // Act
    const auto read_first = pread(fd, &first, 1, 0);
    const auto written = pwrite64(duplicate, "x", 1, 1);
    const int shortened = ftruncate(fd, 2);
    const int flushed = fdatasync(duplicate);
    const auto offset = lseek(duplicate, 0, FILE_CURRENT);
    const auto read_replaced = pread64(duplicate, &replaced, 1, 1);
    const int metadata = fstat(fd, &info);

    // Assert
    require(read_first == 1 && first == 'a' && written == 1);
    require(shortened == 0 && flushed == 0 && offset == 3);
    require(read_replaced == 1 && replaced == 'x' && metadata == 0 && info.st_size == 2);
    require(close(fd) == 0 && close(duplicate) == 0);
    require(unlink(path.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

void access_checks_virtual_file_permissions() {
    // Arrange
    const char* path = "/proc/self/cmdline";

    // Act
    const int readable = access(path, R_OK);
    const int writable = access(path, W_OK);
    const int write_error = errno;
    const int invalid = access(path, 8);
    const int invalid_error = errno;

    // Assert
    require(readable == 0 && writable == -1 && write_error == 13);
    require(invalid == -1 && invalid_error == 22);
}

void faccessat_resolves_relative_disk_files() {
    // Arrange
    char target[32768];
    const auto length = readlink("/proc/self/exe", target, sizeof(target));
    require(length > 0);
    const std::string executable(target, static_cast<size_t>(length));
    const auto slash = executable.rfind('/');
    require(slash != std::string::npos);
    const int directory = open(executable.substr(0, slash).c_str(), O_RDONLY | O_DIRECTORY);
    require(directory >= 3);

    // Act
    const int relative = faccessat(directory, executable.c_str() + slash + 1, R_OK, AT_EACCESS);
    const int absolute = faccessat(-1, executable.c_str(), F_OK, 0);
    const int invalid = faccessat(-1, executable.c_str() + slash + 1, F_OK, 0);
    const int invalid_error = errno;

    // Assert
    require(relative == 0 && absolute == 0);
    require(invalid == -1 && invalid_error == 9);
    require(close(directory) == 0);
}

void virtual_directory_rewinds_and_owns_descriptor() {
    // Arrange
    DIR* directory = opendir("/proc/self");
    require(directory != nullptr);
    const int fd = dirfd(directory);
    require(fd >= 3);

    // Act
    std::string names;
    while (const auto* entry = readdir(directory)) {
        names.append(entry->d_name);
        names.push_back(' ');
    }
    rewinddir(directory);
    const auto* first = readdir64(directory);
    const bool rewound = first && std::string(first->d_name) == ".";
    const int closed = closedir(directory);
    const int stale = fcntl(fd, F_GETFD);

    // Assert
    require(names == ". .. maps cmdline exe ");
    require(rewound && closed == 0 && stale == -1 && errno == 9);
}

void disk_directory_lists_executable_with_file_identity() {
    // Arrange
    char target[32768];
    const auto length = readlink("/proc/self/exe", target, sizeof(target));
    require(length > 0);
    const std::string path(target, static_cast<size_t>(length));
    const auto slash = path.rfind('/');
    require(slash != std::string::npos);
    const auto filename = path.substr(slash + 1);
    DIR* directory = opendir(path.substr(0, slash).c_str());
    require(directory != nullptr);
    struct stat info{};
    require(fstatat(dirfd(directory), filename.c_str(), &info, 0) == 0);

    // Act
    bool found = false;
    errno = 0;
    while (const auto* entry = readdir(directory)) {
        if (filename == entry->d_name) {
            found = entry->d_type == DT_REG && entry->d_ino == info.st_ino;
        }
    }
    const int end_error = errno;

    // Assert
    require(found && end_error == 0);
    require(closedir(directory) == 0);
}

void remapping_preserves_contents_and_supports_shrink_then_regrow() {
    // Arrange
    const auto page = static_cast<size_t>(getpagesize());
    auto* view = static_cast<unsigned char*>(mmap(nullptr, page, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(view != MAP_FAILED);
    view[page - 1] = 79;

    // Act
    const auto refused = mremap(view, page, page * 2, 0);
    const bool preserved = view[page - 1] == 79;
    auto* grown = static_cast<unsigned char*>(mremap(view, page, page * 2, MREMAP_MAYMOVE));
    require(grown != MAP_FAILED);
    const bool moved_data = grown[page - 1] == 79 && grown[page] == 0;
    grown[page] = 12;
    const auto shrunk = mremap(grown, page * 2, page, 0);
    const auto regrown = mremap(grown, page, page * 2, 0);

    // Assert
    require(refused == MAP_FAILED && preserved && moved_data);
    require(shrunk == grown && regrown == grown && grown[page] == 0);
    require(munmap(grown, page * 2) == 0);
}

void memory_advice_zeroes_only_the_selected_anonymous_pages() {
    // Arrange
    const auto page = static_cast<size_t>(getpagesize());
    auto* view = static_cast<unsigned char*>(mmap(nullptr, page * 2, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(view != MAP_FAILED);
    view[0] = 11;
    view[page] = 22;
    view[page * 2 - 1] = 33;

    // Act
    const int hint = posix_madvise(view, page, POSIX_MADV_DONTNEED);
    const bool retained = view[0] == 11;
    const int dont_fork = madvise(view, page, MADV_DONTFORK);
    const int do_fork = madvise(view, page, MADV_DOFORK);
    const bool fork_hints_preserved = view[0] == 11;
    const int reset = madvise(view + page, 1, MADV_DONTNEED);
    const int alignment = madvise(view + 1, page, MADV_NORMAL);
    const int alignment_error = errno;
    const bool zeroed = view[0] == 11 && view[page] == 0 && view[page * 2 - 1] == 0;
    const int unmapped = munmap(view, page * 2);

    // Assert
    require(hint == 0 && retained && dont_fork == 0 && do_fork == 0 &&
            fork_hints_preserved && reset == 0 && zeroed);
    require(alignment == -1 && alignment_error == 22 && unmapped == 0);
}

void mapping_residency_reports_locked_pages() {
    // Arrange
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const size_t page = system.dwPageSize;
    auto* view = static_cast<unsigned char*>(mmap(nullptr, page, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(view != MAP_FAILED);
    unsigned char resident = 0;

    // Act
    const int locked = mlock(view + 1, 1);
    const int queried = mincore(view, 1, &resident);
    const int unlocked = munlock(view + 1, 1);
    const int unaligned = mincore(view + 1, 1, &resident);
    const int alignment_error = errno;
    const int unmapped = munmap(view, page);

    // Assert
    require(locked == 0 && queried == 0 && resident == 1);
    require(unlocked == 0 && unmapped == 0);
    require(unaligned == -1 && alignment_error == 22);
}

void anonymous_mapping_tracks_guest_page_protections() {
    // Arrange
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const auto page = info.dwPageSize;
    auto* memory = static_cast<unsigned char*>(
        mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(memory != MAP_FAILED);
    const auto initial = memory[page];
    memory[page] = 42;
    MEMORY_BASIC_INFORMATION protection{};

    // Act
    const int changed = mprotect(memory + page, page, PROT_READ);
    const auto queried = VirtualQuery(memory + page, &protection, sizeof(protection));
    const auto retained = memory[page];
    const int unmapped = munmap(memory, 2 * page);

    // Assert
    require(initial == 0 && retained == 42);
    require(changed == 0 && queried != 0 && protection.Protect == PAGE_READONLY);
    require(unmapped == 0);
}

void anonymous_mapping_can_unmap_a_prefix_and_keep_the_tail() {
    // Arrange
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const auto page = static_cast<size_t>(info.dwPageSize);
    auto* memory = static_cast<unsigned char*>(
        mmap(nullptr, 3 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(memory != MAP_FAILED);
    memory[page] = 37;
    memory[2 * page] = 73;

    // Act
    const int prefix = munmap(memory, page);
    const auto retained = memory[page] == 37 && memory[2 * page] == 73;
    const int protected_tail = mprotect(memory + page, page, PROT_READ);
    const int tail = munmap(memory + page, 2 * page);

    // Assert
    require(prefix == 0 && retained && protected_tail == 0 && tail == 0);
}

void anonymous_mapping_preserves_per_range_protections_when_trimmed_and_grown() {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const auto page = static_cast<size_t>(info.dwPageSize);
    auto* memory = static_cast<unsigned char*>(
        mmap(nullptr, 3 * page, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(memory != MAP_FAILED);

    memory[page] = 41;
    require(mprotect(memory + page, page, PROT_READ) == 0);
    require(munmap(memory, page) == 0);
    auto* retained = memory + page;

    auto* grown = static_cast<unsigned char*>(
        mremap(retained, 2 * page, 3 * page, MREMAP_MAYMOVE));
    require(grown != MAP_FAILED && grown[0] == 41);
    MEMORY_BASIC_INFORMATION first_protection{};
    require(VirtualQuery(grown, &first_protection, sizeof(first_protection)) != 0);
    require(first_protection.Protect == PAGE_READONLY);
    MEMORY_BASIC_INFORMATION tail_protection{};
    require(VirtualQuery(grown + 2 * page, &tail_protection,
                         sizeof(tail_protection)) != 0);
    require(tail_protection.Protect == PAGE_READWRITE);
    require(mprotect(grown + 2 * page, page, PROT_READ) == 0);
    require(munmap(grown, 3 * page) == 0);
}

void anonymous_mremap_rejects_unreadable_source_ranges() {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const auto page = static_cast<size_t>(info.dwPageSize);
    auto* memory = static_cast<unsigned char*>(
        mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(memory != MAP_FAILED);
    require(mprotect(memory + page, page, PROT_NONE) == 0);

    errno = 0;
    const auto moved = mremap(memory, 2 * page, 3 * page, MREMAP_MAYMOVE);
    const int remap_error = errno;
    require(moved == MAP_FAILED && remap_error == 95);

    require(mprotect(memory + page, page, PROT_READ | PROT_WRITE) == 0);
    memory[0] = 19;
    require(memory[0] == 19 && munmap(memory, 2 * page) == 0);
}

void private_file_mapping_survives_close_and_preserves_file_contents() {
    // Arrange
    const int fd = open("/proc/self/exe", O_RDONLY);
    require(fd >= 3);

    // Act
    auto* view = static_cast<char*>(mmap(nullptr, 2, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0));
    require(view != MAP_FAILED);
    const int closed = close(fd);
    const char original = view[0];
    view[0] = 'X';
    const int second = open("/proc/self/exe", O_RDONLY);
    char underlying = 0;
    const auto bytes = read(second, &underlying, 1);
    const char changed = view[0];

    // Assert
    require(closed == 0 && changed == 'X' && original == 'M');
    require(bytes == 1 && underlying == original);
    require(close(second) == 0 && munmap(view, 2) == 0);
}

void fixed_private_file_mapping_replaces_pages_inside_an_anonymous_reservation() {
    wchar_t executable[32768];
    const DWORD length = GetModuleFileNameW(nullptr, executable, 32768);
    require(length > 3 && length < 32768 && executable[1] == L':');
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, executable, length, nullptr, 0,
                                          nullptr, nullptr);
    require(bytes > 3);
    std::string host(bytes, '\0');
    require(WideCharToMultiByte(CP_UTF8, 0, executable, length, host.data(), bytes,
                                nullptr, nullptr) == bytes);
    std::string guest = "/mnt/" + host.substr(0, 1) + host.substr(2);
    for (auto& ch : guest) if (ch == '\\') ch = '/';
    const int fd = open(guest.c_str(), O_RDONLY);
    require(fd >= 3);
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    void* reservation = mmap(nullptr, system.dwPageSize, PROT_NONE,
        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    require(reservation != MAP_FAILED);

    // ART maps 16 KiB OAT segments into a contiguous anonymous reservation.
    // The first page must be replaced at the exact address despite Windows
    // section-view allocation granularity being larger than the guest page.
    void* replaced = mmap(reservation, system.dwPageSize, PROT_READ,
        MAP_PRIVATE | MAP_FIXED, fd, 0);
    require(replaced == reservation);
    require(std::memcmp(replaced, "MZ", 2) == 0);
    MEMORY_BASIC_INFORMATION memory{};
    require(VirtualQuery(replaced, &memory, sizeof(memory)) &&
            memory.AllocationBase == reservation && memory.State == MEM_COMMIT &&
            memory.Protect == PAGE_READONLY);
    require(close(fd) == 0);
    require(munmap(reservation, system.dwPageSize) == 0);
}

void ashmem_views_share_pages_after_descriptors_close() {
    // Arrange
    const int fd = open("/dev/ashmem", O_RDWR | O_CLOEXEC);
    require(fd >= 3);
    require(ioctl(fd, ASHMEM_SET_NAME, "test-region") == 0);
    require(ioctl(fd, ASHMEM_SET_SIZE, uint64_t{4096}) == 0);
    const int second = dup(fd);
    require(second >= 3);
    char name[ASHMEM_NAME_LEN]{};

    // Act
    const int named = ioctl(second, static_cast<int>(ASHMEM_GET_NAME), name);
    const int size = ioctl(second, ASHMEM_GET_SIZE);
    auto* writer = static_cast<char*>(mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* reader = static_cast<const char*>(mmap(nullptr, 4096, PROT_READ, MAP_SHARED, second, 0));
    require(writer != MAP_FAILED && reader != MAP_FAILED);
    const int resized = ioctl(second, ASHMEM_SET_SIZE, uint64_t{8192});
    const int closed_first = close(fd);
    const int closed_second = close(second);
    writer[17] = 'w';
    const char observed = reader[17];

    // Assert
    require(named == 0 && std::string(name) == "test-region" && size == 4096);
    require(resized == -1 && closed_first == 0 && closed_second == 0 && observed == 'w');
    require(munmap(writer, 4096) == 0);
    require(munmap(const_cast<char*>(reader), 4096) == 0);
}

void binder_descriptor_supports_driver_initialization() {
    const auto read_boot_id = [] {
        const int id = open("/proc/sys/kernel/random/boot_id", O_RDONLY);
        require(id >= 0);
        char bytes[38]{};
        const auto count = read(id, bytes, sizeof(bytes));
        require(close(id) == 0);
        require(count == 37);
        return std::string(bytes, 37);
    };
    const auto boot = read_boot_id();
    require(boot == read_boot_id() && boot[36] == '\n' && boot[14] == '4');
    for (size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) require(boot[i] == '-');
        else require(std::string_view("0123456789abcdef").find(boot[i]) != std::string_view::npos);
    }
    const int fd = open("/dev/binder", O_RDWR | O_CLOEXEC);
    require(fd >= 0);
    int32_t protocol = 0;
    unsigned setting = 1;
    require(ioctl(fd, static_cast<int>(0xc0046209u), &protocol) == 0 && protocol == 8);
    require(ioctl(fd, 0x40046205, &setting) == 0);
    require(ioctl(fd, 0x40046210, &setting) == 0);
    struct BinderWriteRead64 {
        uint64_t write_size, write_consumed, write_buffer;
        uint64_t read_size, read_consumed, read_buffer;
    } write_read{};
    std::array<unsigned char, 68> write_commands{};
    const uint32_t transaction_command = 0x40406300;
    std::memcpy(write_commands.data(), &transaction_command, sizeof(transaction_command));
    std::array<uint32_t, 20> read_commands{};
    write_read.write_size = write_commands.size();
    write_read.write_buffer = reinterpret_cast<uintptr_t>(write_commands.data());
    write_read.read_size = sizeof(read_commands);
    write_read.read_buffer = reinterpret_cast<uintptr_t>(read_commands.data());
    require(ioctl(fd, static_cast<int>(0xc0306201u), &write_read) == 0);
    require(write_read.write_consumed == write_commands.size() && write_read.read_consumed == 8);
    require(read_commands[0] == 0x7206 && read_commands[1] == 0x7205);
    const uint32_t ping_transaction = 0x5f504e47;
    std::memcpy(write_commands.data() + sizeof(transaction_command) + 16,
                &ping_transaction, sizeof(ping_transaction));
    write_read.write_consumed = 0;
    write_read.read_consumed = 0;
    read_commands.fill(0);
    require(ioctl(fd, static_cast<int>(0xc0306201u), &write_read) == 0);
    require(write_read.write_consumed == write_commands.size() && write_read.read_consumed == 72);
    require(read_commands[0] == 0x7206 && read_commands[1] == 0x80407203);
    const uint32_t check_service2_transaction = 4;
    std::memcpy(write_commands.data() + sizeof(transaction_command) + 16,
                &check_service2_transaction, sizeof(check_service2_transaction));
    std::vector<std::byte> service_parcel;
    const auto append_u32 = [&service_parcel](uint32_t value) {
        const auto* bytes = reinterpret_cast<const std::byte*>(&value);
        service_parcel.insert(service_parcel.end(), bytes, bytes + sizeof(value));
    };
    const auto append_string16 = [&append_u32, &service_parcel](std::u16string_view value) {
        append_u32(static_cast<uint32_t>(value.size()));
        const auto* bytes = reinterpret_cast<const std::byte*>(value.data());
        service_parcel.insert(service_parcel.end(), bytes, bytes + value.size() * sizeof(char16_t));
        append_u32(0);
        while (service_parcel.size() % 4) service_parcel.push_back(std::byte{0});
    };
    append_u32(0); // Strict-mode policy.
    append_u32(UINT32_MAX); // Work-source UID.
    append_u32(0x53595354); // Android kernel-Binder Parcel header: "SYST".
    append_string16(u"android.os.IServiceManager");
    append_string16(u"not.registered");
    const uint64_t parcel_size = service_parcel.size();
    const uint64_t parcel_address = reinterpret_cast<uintptr_t>(service_parcel.data());
    std::memcpy(write_commands.data() + sizeof(transaction_command) + 32,
                &parcel_size, sizeof(parcel_size));
    std::memcpy(write_commands.data() + sizeof(transaction_command) + 48,
                &parcel_address, sizeof(parcel_address));
    write_read.write_consumed = 0;
    write_read.read_consumed = 0;
    read_commands.fill(0);
    require(ioctl(fd, static_cast<int>(0xc0306201u), &write_read) == 0);
    require(write_read.read_consumed == 72 && read_commands[1] == 0x80407203);
    uint64_t reply_data_size{}, reply_offsets_size{}, reply_data_address{}, reply_offsets_address{};
    const auto* reply_bytes = reinterpret_cast<const std::byte*>(read_commands.data());
    std::memcpy(&reply_data_size, reply_bytes + 8 + 32, 8);
    std::memcpy(&reply_offsets_size, reply_bytes + 8 + 40, 8);
    std::memcpy(&reply_data_address, reply_bytes + 8 + 48, 8);
    std::memcpy(&reply_offsets_address, reply_bytes + 8 + 56, 8);
    require(reply_data_size == 52 && reply_offsets_size == sizeof(uint64_t) && reply_data_address &&
            reply_offsets_address == reply_data_address + reply_data_size);
    uint64_t object_offset{};
    std::memcpy(&object_offset, reinterpret_cast<const void*>(reply_offsets_address), sizeof(object_offset));
    require(object_offset == 20);
    const auto* service_reply = reinterpret_cast<const uint32_t*>(reply_data_address);
    require(service_reply[0] == 0 && service_reply[1] == 1 && service_reply[2] == 0 &&
            service_reply[3] == 1 && service_reply[4] == 36 && service_reply[5] == 0x73622a85 &&
            service_reply[11] == 0);
    std::array<unsigned char, 12> free_buffer_command{};
    const uint32_t free_buffer = 0x40086303;
    std::memcpy(free_buffer_command.data(), &free_buffer, sizeof(free_buffer));
    std::memcpy(free_buffer_command.data() + sizeof(free_buffer), &reply_data_address,
                sizeof(reply_data_address));
    write_read.write_size = free_buffer_command.size();
    write_read.write_buffer = reinterpret_cast<uintptr_t>(free_buffer_command.data());
    write_read.write_consumed = 0;
    write_read.read_consumed = 0;
    require(ioctl(fd, static_cast<int>(0xc0306201u), &write_read) == 0 &&
            write_read.write_consumed == free_buffer_command.size());
    constexpr size_t length = 1024 * 1024 - 8192;
    void* view = mmap(nullptr, length, PROT_READ, MAP_PRIVATE | 0x4000, fd, 0);
    require(view != MAP_FAILED);
    require(munmap(view, length) == 0);
    require(ioctl(fd, static_cast<int>(0xc0306201u), &setting) == -1);
    require(close(fd) == 0);
}

void ashmem_protection_mask_limits_new_views() {
    // Arrange
    const int fd = open("/dev/ashmem", O_RDWR);
    require(fd >= 3);
    require(ioctl(fd, ASHMEM_SET_SIZE, uint64_t{4096}) == 0);
    require(ioctl(fd, ASHMEM_SET_PROT_MASK, uint64_t{PROT_READ}) == 0);

    // Act
    const auto denied = mmap(nullptr, 4096, PROT_WRITE, MAP_SHARED, fd, 0);
    const int map_error = errno;
    auto* view = mmap(nullptr, 4096, PROT_READ, MAP_SHARED, fd, 0);
    require(view != MAP_FAILED);
    const int changed = mprotect(view, 4096, PROT_READ | PROT_WRITE);
    const int protect_error = errno;

    // Assert
    require(denied == MAP_FAILED && map_error == 13);
    require(changed == -1 && protect_error == 13);
    require(munmap(view, 4096) == 0 && close(fd) == 0);
}

void guest_working_directory_controls_relative_paths() {
    // Arrange
    const int directory = open("/proc/self", O_RDONLY | O_DIRECTORY);
    require(directory >= 3);
    char cwd[64]{};
    char target[32]{};
    struct stat info{};

    // Act
    const int moved = fchdir(directory);
    const int closed = close(directory);
    const int metadata = fstatat(AT_FDCWD, "cmdline", &info, 0);
    const auto linked = readlink("./exe", target, sizeof(target));
    const auto working = getcwd(cwd, sizeof(cwd));
    const int reset = chdir("../..");

    // Assert
    require(moved == 0 && closed == 0 && metadata == 0 && S_ISREG(info.st_mode));
    require(linked >= 5 && std::string_view(target, 5) == "/mnt/");
    require(working == cwd && std::string(cwd) == "/proc/self" && reset == 0);
    require(getcwd(cwd, sizeof(cwd)) == cwd && std::string(cwd) == "/");
}

void drives_directory_lists_windows_drive_letters() {
    // Arrange
    const DWORD expected = GetLogicalDrives();
    DIR* directory = opendir("/mnt");
    require(directory != nullptr && expected != 0);

    // Act
    DWORD seen = 0;
    while (const auto* entry = readdir(directory)) {
        const char ch = entry->d_name[0];
        if (ch >= 'a' && ch <= 'z' && entry->d_name[1] == '\0' && entry->d_type == DT_DIR) {
            seen |= 1UL << (ch - 'a');
        }
    }

    // Assert
    require(seen == expected && closedir(directory) == 0);
}

void nonblocking_pipe_tracks_duplicated_writer_lifetime() {
    // Arrange
    int ends[2]{};
    require(pipe2(ends, O_NONBLOCK | O_CLOEXEC) == 0);
    const int writer = dup(ends[1]);
    require(writer >= 3);
    struct stat identity{};
    struct stat peer{};
    require(fstat(ends[0], &identity) == 0 && fstat(writer, &peer) == 0);
    char byte = 0;

    // Act
    const int flags = fcntl(ends[0], F_GETFD);
    const auto empty = read(ends[0], &byte, 1);
    const int empty_error = errno;
    const int closed = close(ends[1]);
    const auto sent = write(writer, "x", 1);
    const auto received = read(ends[0], &byte, 1);
    const int last_closed = close(writer);
    const auto eof = read(ends[0], &byte, 1);

    // Assert
    require(flags == FD_CLOEXEC && S_ISFIFO(identity.st_mode) && identity.st_ino == peer.st_ino);
    require(empty == -1 && empty_error == 11 && closed == 0);
    require(sent == 1 && received == 1 && byte == 'x' && last_closed == 0 && eof == 0);
    require(close(ends[0]) == 0);
}

void pipe_reports_broken_write_after_reader_closes() {
    // Arrange
    int ends[2]{};
    require(pipe(ends) == 0);
    require(close(ends[0]) == 0);

    // Act
    const auto result = write(ends[1], "x", 1);
    const int error = errno;

    // Assert
    require(result == -1 && error == 32);
    require(close(ends[1]) == 0);
}

void eventfd_wakes_poll_and_shares_semaphore_count() {
    // Arrange
    const int counter = eventfd(0, EFD_NONBLOCK | EFD_SEMAPHORE);
    require(counter >= 3);
    const int duplicate = dup(counter);
    require(duplicate >= 3);
    struct pollfd item{counter, POLLIN, 0};
    const int empty = poll(&item, 1, 0);
    std::thread producer([&] {
        Sleep(15);
        require(eventfd_write(duplicate, 2) == 0);
    });

    // Act
    const int ready = poll(&item, 1, 1000);
    producer.join();
    eventfd_t first = 0;
    eventfd_t second = 0;
    const int read_first = eventfd_read(counter, &first);
    const int read_second = eventfd_read(duplicate, &second);
    const int drained = poll(&item, 1, 0);

    // Assert
    require(empty == 0 && ready == 1 && drained == 0);
    require(read_first == 0 && read_second == 0 && first == 1 && second == 1);
    require(close(duplicate) == 0 && close(counter) == 0);
}

void poll_reports_pipe_data_hangup_and_invalid_descriptors() {
    // Arrange
    int ends[2];
    require(pipe(ends) == 0);
    require(write(ends[1], "x", 1) == 1 && close(ends[1]) == 0);
    struct pollfd items[] = {{ends[0], POLLIN, 0}, {ends[1], 0, 0}, {-1, POLLIN, 1}};

    // Act
    const int ready = poll(items, 3, 0);

    // Assert
    require(ready == 2 && items[0].revents == (POLLIN | POLLHUP));
    require(items[1].revents == POLLNVAL && items[2].revents == 0);
    require(close(ends[0]) == 0);
}

void loopback_socket_integrates_with_guest_descriptors() {
    // Arrange
    const int listener = bionic_socket(BIONIC_AF_INET, BIONIC_SOCK_STREAM, 0);
    require(listener >= 3);
    bionic_sockaddr endpoint{};
    endpoint.sa_family = BIONIC_AF_INET;
    endpoint.sa_data[2] = 127;
    endpoint.sa_data[5] = 1;
    require(bionic_bind(listener, &endpoint, sizeof(endpoint)) == 0);
    require(bionic_listen(listener, 1) == 0);
    bionic_socklen_t size = sizeof(endpoint);
    require(bionic_getsockname(listener, &endpoint, &size) == 0 && size == sizeof(endpoint));
    const int client = bionic_socket(BIONIC_AF_INET, BIONIC_SOCK_STREAM, 0);
    require(client >= 3 && bionic_connect(client, &endpoint, size) == 0);
    const int server = bionic_accept4(listener, nullptr, nullptr, BIONIC_SOCK_CLOEXEC);
    require(server >= 3);
    const int duplicate = dup(server);
    require(duplicate >= 3);
    struct stat info{};
    require(fstat(duplicate, &info) == 0);

    // Act
    const int flags = fcntl(server, F_GETFD);
    const int closed = close(server);
    const auto sent = write(client, "x", 1);
    struct pollfd item{duplicate, POLLIN, 0};
    const int ready = poll(&item, 1, 1000);
    const short initial_events = item.revents;
    char byte = 0;
    const auto received = read(duplicate, &byte, 1);
    const char initial_byte = byte;

    // JDWP uses separate threads to read and write the same blocking socket.
    std::atomic<bool> receive_started{false};
    int64_t simultaneous_read = -1;
    int64_t simultaneous_write = -1;
    char inbound = 0, outbound = 0;
    std::thread reader([&] {
        receive_started.store(true);
        receive_started.notify_one();
        simultaneous_read = bionic_recv(client, &inbound, 1, 0);
    });
    receive_started.wait(false);
    Sleep(30);
    std::thread writer([&] { simultaneous_write = bionic_send(client, "y", 1, 0); });
    item.revents = 0;
    const int duplex_ready = poll(&item, 1, 1000);
    if (duplex_ready == 1 && (item.revents & POLLIN))
        bionic_recv(duplicate, &outbound, 1, 0);
    const auto released = bionic_send(duplicate, "z", 1, 0);
    reader.join();
    writer.join();
    const int shutdown = bionic_shutdown(client, 1);
    const auto eof = bionic_recv(duplicate, &byte, 1, 0);

    // Assert
    require(S_ISSOCK(info.st_mode) && flags == FD_CLOEXEC && closed == 0);
    require(sent == 1 && ready == 1 && (initial_events & POLLIN) && received == 1 && initial_byte == 'x');
    require(duplex_ready == 1 && outbound == 'y' && released == 1 && inbound == 'z' &&
            simultaneous_read == 1 && simultaneous_write == 1);
    require(shutdown == 0 && eof == 0);
    require(close(duplicate) == 0 && close(client) == 0 && close(listener) == 0);
}

void epoll_rearms_oneshot_registration_and_preserves_guest_data() {
    // Arrange
    const int waiter = epoll_create1(EPOLL_CLOEXEC);
    const int counter = eventfd(1, EFD_NONBLOCK);
    require(waiter >= 3 && counter >= 3);
    epoll_event registration{};
    registration.events = EPOLLIN | EPOLLONESHOT;
    registration.data.u64 = 0x1122334455667788ULL;
    require(epoll_ctl(waiter, EPOLL_CTL_ADD, counter, &registration) == 0);
    epoll_event first{};
    epoll_event second{};

    // Act
    const int ready = epoll_wait(waiter, &first, 1, 0);
    const int disabled = epoll_wait(waiter, &second, 1, 0);
    const int rearmed = epoll_ctl(waiter, EPOLL_CTL_MOD, counter, &registration);
    const int ready_again = epoll_wait(waiter, &second, 1, 0);

    // Assert
    require(ready == 1 && disabled == 0 && rearmed == 0 && ready_again == 1);
    require(first.events == EPOLLIN && second.events == EPOLLIN);
    require(first.data.u64 == registration.data.u64 && second.data.u64 == registration.data.u64);
    require(close(waiter) == 0 && close(counter) == 0);
}

void epoll_registers_guest_socketpair_for_display_event_delivery() {
    int sockets[2]{-1, -1};
    require(bionic_socketpair(BIONIC_AF_UNIX,
        BIONIC_SOCK_STREAM | BIONIC_SOCK_NONBLOCK | BIONIC_SOCK_CLOEXEC, 0, sockets) == 0);
    const int waiter = epoll_create1(EPOLL_CLOEXEC);
    require(waiter >= 3);

    epoll_event registration{};
    registration.events = EPOLLIN;
    registration.data.u64 = 0x7673796e;
    const int added = epoll_ctl(waiter, EPOLL_CTL_ADD, sockets[0], &registration);
    const auto sent = write(sockets[1], "vsync", 5);
    epoll_event ready_event{};
    const int ready = epoll_wait(waiter, &ready_event, 1, 1000);
    char bytes[8]{};
    const auto received = read(sockets[0], bytes, sizeof(bytes));

    require(added == 0 && sent == 5 && ready == 1 &&
            ready_event.events == EPOLLIN && ready_event.data.u64 == registration.data.u64);
    require(received == 5 && std::string_view(bytes, 5) == "vsync");
    require(close(waiter) == 0 && close(sockets[0]) == 0 && close(sockets[1]) == 0);
}

void raw_guest_epoll_observes_eventfd_readiness() {
    // Arrange
    const auto counter = static_cast<int>(winand_guest_raw_syscall(290, 0, EFD_NONBLOCK, 0, 0, 0, 0));
    const auto poller = static_cast<int>(winand_guest_raw_syscall(291, EPOLL_CLOEXEC, 0, 0, 0, 0, 0));
    require(counter >= 0 && poller >= 0);
    epoll_event registration{};
    registration.events = EPOLLIN;
    registration.data.u64 = 0x123456789ULL;
    epoll_event received{};

    // Act
    const auto added = winand_guest_raw_syscall(233, poller, EPOLL_CTL_ADD, counter,
        reinterpret_cast<uintptr_t>(&registration), 0, 0);
    const auto empty = winand_guest_raw_syscall(232, poller, reinterpret_cast<uintptr_t>(&received), 1, 0, 0, 0);
    const auto written = eventfd_write(counter, 1);
    const auto ready = winand_guest_raw_syscall(232, poller, reinterpret_cast<uintptr_t>(&received), 1, 0, 0, 0);

    // Assert
    require(added == 0 && empty == 0 && written == 0 && ready == 1);
    require((received.events & EPOLLIN) && received.data.u64 == registration.data.u64);
    require(close(poller) == 0 && close(counter) == 0);
}

void epoll_keeps_registration_until_last_duplicate_closes() {
    // Arrange
    const int waiter = epoll_create(1);
    const int counter = eventfd(0, 0);
    const int duplicate = dup(counter);
    require(waiter >= 3 && counter >= 3 && duplicate >= 3);
    epoll_event registration{};
    registration.events = EPOLLIN;
    registration.data.fd = counter;
    require(epoll_ctl(waiter, EPOLL_CTL_ADD, counter, &registration) == 0);
    require(close(counter) == 0);
    std::thread producer([&] {
        Sleep(15);
        require(eventfd_write(duplicate, 1) == 0);
    });

    // Act
    epoll_event received{};
    const int ready = epoll_wait(waiter, &received, 1, 1000);
    producer.join();
    const int last_closed = close(duplicate);
    const int removed = epoll_wait(waiter, &received, 1, 0);

    // Assert
    require(ready == 1 && received.events == EPOLLIN && received.data.fd == counter);
    require(last_closed == 0 && removed == 0 && close(waiter) == 0);
}

void udp_reports_source_address_and_discards_truncated_tail() {
    // Arrange
    const int receiver = bionic_socket(BIONIC_AF_INET, BIONIC_SOCK_DGRAM | BIONIC_SOCK_NONBLOCK, 0);
    const int sender = bionic_socket(BIONIC_AF_INET, BIONIC_SOCK_DGRAM, 0);
    require(receiver >= 3 && sender >= 3);
    bionic_sockaddr endpoint{};
    endpoint.sa_family = BIONIC_AF_INET;
    endpoint.sa_data[2] = 127;
    endpoint.sa_data[5] = 1;
    require(bionic_bind(receiver, &endpoint, sizeof(endpoint)) == 0);
    bionic_socklen_t endpoint_size = sizeof(endpoint);
    require(bionic_getsockname(receiver, &endpoint, &endpoint_size) == 0);
    int option = 1;
    require(bionic_setsockopt(sender, BIONIC_SOL_SOCKET, BIONIC_SO_BROADCAST,
                              &option, sizeof(option)) == 0);

    // Act
    bionic_socklen_t option_size = sizeof(option);
    const int got_option = bionic_getsockopt(sender, BIONIC_SOL_SOCKET, BIONIC_SO_BROADCAST,
                                             &option, &option_size);
    const auto sent = bionic_sendto(sender, "abc", 3, 0, &endpoint, endpoint_size);
    struct pollfd item{receiver, POLLIN, 0};
    const int ready = poll(&item, 1, 1000);
    bionic_sockaddr source{};
    bionic_socklen_t source_size = sizeof(source);
    char prefix[2]{};
    const auto received = bionic_recvfrom(receiver, prefix, sizeof(prefix), 0, &source, &source_size);
    const auto second = bionic_recv(receiver, prefix, sizeof(prefix), 0);
    const int receive_error = errno;

    // Assert
    require(got_option == 0 && option != 0 && option_size == sizeof(option));
    require(sent == 3 && ready == 1 && received == 2 && std::string_view(prefix, 2) == "ab");
    require(source_size == sizeof(source) && source.sa_family == BIONIC_AF_INET);
    require(source.sa_data[2] == 127 && source.sa_data[5] == 1);
    require(second == -1 && receive_error == 11);
    require(close(sender) == 0 && close(receiver) == 0);
}

void ipv6_message_io_scatters_data_and_marks_truncation() {
    // Arrange
    struct IPv6Address {
        uint16_t family;
        uint16_t port;
        uint32_t flow;
        unsigned char address[16];
        uint32_t scope;
    };
    static_assert(sizeof(IPv6Address) == 28);
    const int receiver = bionic_socket(BIONIC_AF_INET6, BIONIC_SOCK_DGRAM | BIONIC_SOCK_NONBLOCK, 0);
    const int sender = bionic_socket(BIONIC_AF_INET6, BIONIC_SOCK_DGRAM, 0);
    require(receiver >= 3 && sender >= 3);
    IPv6Address destination{};
    destination.family = BIONIC_AF_INET6;
    destination.address[15] = 1;
    auto* endpoint = reinterpret_cast<bionic_sockaddr*>(&destination);
    require(bionic_bind(receiver, endpoint, sizeof(destination)) == 0);
    bionic_socklen_t endpoint_length = sizeof(destination);
    require(bionic_getsockname(receiver, endpoint, &endpoint_length) == 0);
    char first[] = "ab";
    char second[] = "cd";
    struct iovec payload[] = {{first, 2}, {second, 2}};
    bionic_msghdr outgoing{endpoint, endpoint_length, payload, 2, nullptr, 0, 0};
    char prefix = 0;
    char body[2]{};
    struct iovec buffers[] = {{&prefix, 1}, {body, sizeof(body)}};
    IPv6Address source{};
    bionic_msghdr incoming{&source, sizeof(source), buffers, 2, nullptr, 0, 0};

    // Act
    const auto sent = bionic_sendmsg(sender, &outgoing, 0);
    struct pollfd item{receiver, POLLIN, 0};
    const int ready = poll(&item, 1, 1000);
    const auto received = bionic_recvmsg(receiver, &incoming, 0);

    // Assert
    require(sent == 4 && ready == 1 && received == 3);
    require(prefix == 'a' && std::string_view(body, 2) == "bc");
    require(incoming.msg_flags == BIONIC_MSG_TRUNC && incoming.msg_namelen == sizeof(source));
    require(source.family == BIONIC_AF_INET6 && source.address[15] == 1);
    require(close(sender) == 0 && close(receiver) == 0);
}

void vector_io_gathers_and_scatters_a_single_pipe_transfer() {
    // Arrange
    int ends[2];
    require(pipe2(ends, O_NONBLOCK) == 0);
    char a[] = "ab";
    char b[] = "cd";
    const iovec output[] = {{a, 2}, {nullptr, 0}, {b, 2}};
    char first = '?';
    char rest[] = "????";
    const iovec input[] = {{&first, 1}, {rest, 4}};

    // Act
    const auto written = writev(ends[1], output, 3);
    const auto received = readv(ends[0], input, 2);

    // Assert
    require(written == 4 && received == 4);
    require(first == 'a' && std::string_view(rest, 4) == "bcd?");
    require(close(ends[0]) == 0 && close(ends[1]) == 0);
}

void positioned_vector_io_leaves_sequential_offset_unchanged() {
    // Arrange
    const auto directory = create_test_directory();
    const auto path = directory + "/vector";
    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    require(fd >= 3 && write(fd, "abcd", 4) == 4);
    char replacements[] = "XY";
    const iovec output[] = {{replacements, 1}, {replacements + 1, 1}};
    char first[2]{};
    char last[2]{};
    const iovec input[] = {{first, 2}, {last, 2}};

    // Act
    const auto written = pwritev(fd, output, 2, 1);
    const auto received = preadv64v2(fd, input, 2, 0, 0);
    const auto offset = lseek(fd, 0, FILE_CURRENT);

    // Assert
    require(written == 2 && received == 4 && offset == 4);
    require(std::string_view(first, 2) == "aX" && std::string_view(last, 2) == "Yd");
    require(close(fd) == 0 && unlink(path.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

int BIONIC_CALL omit_dot_entries(const struct dirent64* entry) {
    return entry->d_name[0] != '.';
}

void scandirat_filters_and_sorts_virtual_directory_entries() {
    // Arrange
    const int fd = open("/proc", O_RDONLY | O_DIRECTORY);
    require(fd >= 3);
    struct dirent64** entries = nullptr;

    // Act
    const int count = scandirat64(fd, "self", &entries, omit_dot_entries, alphasort64);

    // Assert
    require(count == 3 && entries);
    require(std::string_view(entries[0]->d_name) == "cmdline");
    require(std::string_view(entries[1]->d_name) == "exe");
    require(std::string_view(entries[2]->d_name) == "maps");
    for (int i = 0; i < count; ++i) std::free(entries[i]);
    std::free(entries);
    require(close(fd) == 0);
}

void seekdir_restores_cookie_for_reentrant_read() {
    // Arrange
    DIR* directory = opendir("/proc/self");
    require(directory != nullptr);
    require(readdir(directory) != nullptr);
    const auto cookie = telldir(directory);
    require(readdir(directory) != nullptr && readdir(directory) != nullptr);
    struct dirent entry{};
    struct dirent* result = nullptr;

    // Act
    seekdir(directory, cookie);
    const int error = readdir_r(directory, &entry, &result);
    const auto next_cookie = telldir(directory);

    // Assert
    require(error == 0 && result == &entry && std::string_view(entry.d_name) == "..");
    require(next_cookie == entry.d_off && next_cookie > cookie);
    require(closedir(directory) == 0);
}

void proc_maps_reports_file_view_offset_and_identity() {
    // Arrange
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto page = system.dwPageSize;
    const auto directory = create_test_directory();
    const auto path = directory + "/maps-view";
    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    require(fd >= 3 && ftruncate(fd, 2 * page) == 0);
    struct stat identity{};
    require(fstat(fd, &identity) == 0);
    void* view = mmap(nullptr, page, PROT_READ, MAP_PRIVATE, fd, page);
    require(view != MAP_FAILED && close(fd) == 0);

    // Act
    const int maps = open("/proc/self/maps", O_RDONLY);
    require(maps >= 3);
    std::string contents;
    char block[4096];
    int64_t count;
    while ((count = read(maps, block, sizeof(block))) > 0) {
        contents.append(block, static_cast<size_t>(count));
    }
    const auto path_index = contents.find(path);
    require(path_index != std::string::npos);
    const auto line_start = contents.rfind('\n', path_index);
    unsigned long long start = 0, end = 0, offset = 0, major = 0, minor = 0, inode = 0;
    char permissions[5]{};
    const int fields = sscanf_s(contents.c_str() + (line_start == std::string::npos ? 0 : line_start + 1),
        "%llx-%llx %4s %llx %llx:%llx %llu", &start, &end, permissions, 5u,
        &offset, &major, &minor, &inode);

    // Assert
    require(count == 0 && fields == 7 && start == reinterpret_cast<uintptr_t>(view));
    require(end - start == page && offset == page && inode == identity.st_ino);
    require(std::string_view(permissions) == "r--p");
    require(close(maps) == 0 && munmap(view, page) == 0);
    require(unlink(path.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

void guest_entropy_apis_validate_flags_and_lengths() {
    // Arrange
    unsigned char bytes[256]{};

    // Act
    const auto random = getrandom(bytes, sizeof(bytes), GRND_NONBLOCK);
    const int entropy = getentropy(bytes, sizeof(bytes));
    const int too_large = getentropy(bytes, sizeof(bytes) + 1);
    const int size_error = errno;
    const auto invalid = getrandom(bytes, sizeof(bytes), GRND_RANDOM | GRND_INSECURE);
    const int flags_error = errno;

    // Assert
    require(random == sizeof(bytes) && entropy == 0);
    require(too_large == -1 && size_error == 5 && invalid == -1 && flags_error == 22);
    require(arc4random_uniform(0) == 0 && arc4random_uniform(1) == 0);
    for (int sample = 0; sample < 16; ++sample) require(arc4random_uniform(7) < 7);
}

void statvfs_reports_the_same_disk_by_path_and_descriptor() {
    // Arrange
    const int fd = open("/proc/self/exe", O_RDONLY);
    require(fd >= 3);
    struct statvfs by_path{};
    struct statvfs64 by_descriptor{};

    // Act
    const int path_status = statvfs("/proc/self/exe", &by_path);
    const int fd_status = fstatvfs64(fd, &by_descriptor);

    // Assert
    require(path_status == 0 && fd_status == 0);
    require(by_path.f_fsid == by_descriptor.f_fsid && by_path.f_bsize == by_descriptor.f_bsize);
    require(by_path.f_frsize > 0 && by_path.f_blocks > 0 && by_path.f_namemax > 0);
    require(by_path.f_bavail <= by_path.f_bfree);
    require(close(fd) == 0);
}

void statfs_identifies_proc_pipe_and_disk_filesystems() {
    // Arrange
    int ends[2];
    require(pipe(ends) == 0);
    struct statfs proc{};
    struct statfs pipe_fs{};
    struct statfs64 disk{};
    struct statvfs disk_capacity{};

    // Act
    const int proc_status = statfs("/proc/self/maps", &proc);
    const int pipe_status = fstatfs(ends[0], &pipe_fs);
    const int disk_status = statfs64("/proc/self/exe", &disk);
    const int capacity_status = statvfs("/proc/self/exe", &disk_capacity);

    // Assert
    require(proc_status == 0 && proc.f_type == PROC_SUPER_MAGIC);
    require(pipe_status == 0 && pipe_fs.f_type == PIPEFS_MAGIC);
    require(disk_status == 0 && capacity_status == 0);
    require(disk.f_blocks == disk_capacity.f_blocks && disk.f_namelen == disk_capacity.f_namemax);
    require(close(ends[0]) == 0 && close(ends[1]) == 0);
}

void timestamp_updates_preserve_omitted_fields() {
    // Arrange
    const auto directory = create_test_directory();
    const auto path = directory + "/timestamp";
    const int directory_fd = open(directory.c_str(), O_RDONLY | O_DIRECTORY);
    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    require(directory_fd >= 3 && fd >= 3);
    const bionic_timespec original[] = {{1700000000, 123456700}, {1700000001, 0}};
    const bionic_timespec changed[] = {{0, UTIME_OMIT}, {1700000010, 765432100}};
    struct stat info{};

    // Act
    const int initialized = utimensat(directory_fd, "timestamp", original, 0);
    const int modified = futimens(fd, changed);
    const int queried = fstat(fd, &info);

    // Assert
    require(initialized == 0 && modified == 0 && queried == 0);
    require(info.st_atim.tv_sec == original[0].tv_sec && info.st_atim.tv_nsec == original[0].tv_nsec);
    require(info.st_mtim.tv_sec == changed[1].tv_sec && info.st_mtim.tv_nsec == changed[1].tv_nsec);
    require(close(fd) == 0 && close(directory_fd) == 0);
    require(unlink(path.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

void sendfile_preserves_explicit_offset_and_reports_partial_pipe_writes() {
    // Arrange
    const auto directory = create_test_directory();
    const auto path = directory + "/source";
    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    require(fd >= 3);
    int pipe_fds[2]{};
    require(pipe2(pipe_fds, O_NONBLOCK) == 0);
    const std::string payload = "abc" + std::string(70000, 'x');
    require(write(fd, payload.data(), payload.size()) == static_cast<int64_t>(payload.size()));
    require(lseek(fd, 1, SEEK_SET) == 1);
    int64_t offset = 2;
    char bytes[2]{};

    // Act
    const auto written = sendfile(pipe_fds[1], fd, &offset, payload.size());
    const auto original = lseek(fd, 0, SEEK_CUR);
    const auto received = read(pipe_fds[0], bytes, sizeof(bytes));
    const int sink = open("/dev/null", O_WRONLY);
    require(sink >= 3);
    const auto sequential = sendfile64(sink, fd, nullptr, 3);

    // Assert
    require(written > 2 && written < static_cast<int64_t>(payload.size()));
    require(offset == written + 2 && original == 1 && received == 2);
    require(bytes[0] == 'c' && bytes[1] == 'x');
    require(sequential == 3 && lseek(fd, 0, SEEK_CUR) == 4);
    require(close(sink) == 0 && close(pipe_fds[1]) == 0 && close(pipe_fds[0]) == 0);
    require(close(fd) == 0 && unlink(path.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

void splice_copies_file_data_to_a_pipe_at_an_explicit_offset() {
    // Arrange
    const auto directory = create_test_directory();
    const auto path = directory + "/source";
    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    int ends[2]{};
    require(fd >= 3 && pipe2(ends, O_NONBLOCK) == 0);
    require(write(fd, "abc", 3) == 3);
    int64_t offset = 1;
    int64_t pipe_offset = 0;
    char data[2]{};

    // Act
    const auto invalid = splice(fd, &offset, ends[1], &pipe_offset, 2, 0);
    const int error = errno;
    const auto transferred = splice(fd, &offset, ends[1], nullptr, 2, 2);
    const auto received = read(ends[0], data, sizeof(data));

    // Assert
    require(invalid == -1 && error == 29);
    require(transferred == 2 && received == 2 && std::string_view(data, 2) == "bc");
    require(offset == 3 && lseek(fd, 0, SEEK_CUR) == 3);
    require(close(ends[0]) == 0 && close(ends[1]) == 0 && close(fd) == 0);
    require(unlink(path.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

void file_mode_updates_are_visible_by_path_and_descriptor() {
    // Arrange
    const auto directory = create_test_directory();
    const auto path = directory + "/mode";
    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    const int parent = open(directory.c_str(), O_RDONLY | O_DIRECTORY);
    require(fd >= 3 && parent >= 3);
    struct stat readonly{};
    struct stat writable{};

    // Act
    const int cleared = fchmodat(parent, "mode", 0444, 0);
    const int queried_readonly = fstat(fd, &readonly);
    const int restored = fchmod(fd, 0644);
    const int queried_writable = stat(path.c_str(), &writable);

    // Assert
    require(cleared == 0 && queried_readonly == 0 && (readonly.st_mode & 0222) == 0);
    require(restored == 0 && queried_writable == 0 && (writable.st_mode & 0200) != 0);
    require(close(fd) == 0 && close(parent) == 0);
    require(unlink(path.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

void file_allocation_preserves_data_and_descriptor_offset() {
    // Arrange
    const auto directory = create_test_directory();
    const auto path = directory + "/allocation";
    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    require(fd >= 3);
    require(write(fd, "abc", 3) == 3 && lseek(fd, 1, SEEK_SET) == 1);
    struct stat before{};
    struct stat after{};
    char contents[4]{};
    char last_byte = 'x';

    // Act
    const int reserved = fallocate(fd, FALLOC_FL_KEEP_SIZE, 0, 8192);
    const int queried_before = fstat(fd, &before);
    const int extended = posix_fallocate64(fd, 0, 8192);
    const int queried_after = fstat(fd, &after);
    const auto original = pread(fd, contents, 3, 0);
    const auto tail = pread(fd, &last_byte, 1, 8191);

    // Assert
    require(reserved == 0 && queried_before == 0 && before.st_size == 3);
    require(extended == 0 && queried_after == 0 && after.st_size == 8192);
    require(original == 3 && contents[0] == 'a' && contents[1] == 'b' && contents[2] == 'c');
    require(tail == 1 && last_byte == 0 && lseek(fd, 0, SEEK_CUR) == 1);
    require(close(fd) == 0);
    require(unlink(path.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

void temporary_stream_supports_readback_and_closes_its_descriptor() {
    // Arrange
    auto* stream = bionic_tmpfile();
    require(stream);
    const int fd = bionic_fileno(stream);
    char buffer[4]{};

    // Act
    const auto written = bionic_fwrite("temp", 1, 4, stream);
    const int seek = bionic_fseek(stream, 0, SEEK_SET);
    const auto received = bionic_fread(buffer, 1, sizeof(buffer), stream);
    const int closed = bionic_fclose(stream);

    // Assert
    require(written == 4 && seek == 0 && received == 4);
    require(std::string_view(buffer, sizeof(buffer)) == "temp");
    require(closed == 0 && read(fd, buffer, sizeof(buffer)) == -1 && errno == 9);
}

void process_memory_read_gathers_vectors_and_stops_at_invalid_memory() {
    // Arrange
    char source[] = "abcde";
    char first[2]{};
    char second[4]{};
    const iovec local[] = {{first, sizeof(first)}, {second, sizeof(second)}};
    const iovec remote[] = {{source, 3}, {source + 3, 2}, {nullptr, 1}};

    // Act
    const auto copied = process_vm_readv(getpid(), local, 2, remote, 3, 0);
    const auto invalid = process_vm_readv(getpid(), local, 2, remote + 2, 1, 0);
    const int error = errno;

    // Assert
    require(copied == 5 && std::string_view(first, 2) == "ab");
    require(std::string_view(second, 3) == "cde" && second[3] == 0);
    require(invalid == -1 && error == 14);
}

void guest_symlink_reports_its_relative_target_and_follows_it() {
    // Arrange
    const auto directory = create_test_directory();
    const auto target = directory + "/target";
    const auto path = directory + "/alias";
    const int dir = open(directory.c_str(), O_RDONLY | O_DIRECTORY);
    require(dir >= 3);
    const int fd = open(target.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    require(fd >= 3 && write(fd, "a", 1) == 1 && close(fd) == 0);
    char name[8] = ".......";

    // Act
    const auto regular = readlink(target.c_str(), name, sizeof(name));
    const int regular_error = errno;
    const int created = symlinkat("target", dir, "alias");
    const int creation_error = errno;

    // Assert
    require(regular == -1 && regular_error == 22);
    if (created == 0) {
        struct stat metadata{};
        require(lstat(path.c_str(), &metadata) == 0 && S_ISLNK(metadata.st_mode));
        require(readlinkat(dir, "alias", name, sizeof(name)) == 6);
        require(std::string_view(name, 7) == "target.");
        const int followed = open(path.c_str(), O_RDONLY);
        char value{};
        require(followed >= 3 && read(followed, &value, 1) == 1 && value == 'a');
        require(close(followed) == 0 && unlink(path.c_str()) == 0);
    } else {
        require(creation_error == 1);
    }
    require(close(dir) == 0 && unlink(target.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

void prctl_names_guest_anonymous_mappings_in_proc_maps() {
    // Arrange
    const size_t length = getpagesize();
    void* const memory = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    require(memory != MAP_FAILED);
    char thread_name[16]{};

    // Act
    const int named = prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, memory, length, "fixture-vma");
    const int queried = prctl(PR_GET_NAME, thread_name);
    const int fd = open("/proc/self/maps", O_RDONLY);
    require(fd >= 0);
    std::string maps;
    char bytes[4096];
    int64_t read_count;
    while ((read_count = read(fd, bytes, sizeof(bytes))) > 0) maps.append(bytes, read_count);

    // Assert
    require(named == 0 && queried == 0 && thread_name[0] != '\0');
    require(read_count == 0 && maps.find("[anon:fixture-vma]") != std::string::npos);
    require(close(fd) == 0 && munmap(memory, length) == 0);
}

int BIONIC_CALL verify_depth_first_walk(const char* path, const struct stat*, int type, FTW* position) {
    const std::string_view name(path + position->base);
    if (type == FTW_F && position->level == 1 && name == "child") return 73;
    return 74;
}

void nftw_visits_children_before_directories_and_propagates_stop() {
    // Arrange
    const auto directory = create_test_directory();
    const auto child = directory + "/child";
    const int fd = open(child.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    require(fd >= 3 && close(fd) == 0);

    // Act
    const int walked = nftw(directory.c_str(), verify_depth_first_walk, 1, FTW_PHYS | FTW_DEPTH);

    // Assert
    require(walked == 73);
    require(unlink(child.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

void guest_credentials_match_file_ownership_and_local_process_group() {
    // Arrange
    const auto directory = create_test_directory();
    const auto child = directory + "/child";
    const int fd = open(child.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    require(fd >= 3);
    struct stat info{};

    // Act
    const auto* account = getpwnam("u0_a0");
    const int queried = fstat(fd, &info);
    const int unchanged = fchown(fd, getuid(), getgid());
    const int forbidden = fchown(fd, 0, UINT32_MAX);
    const int error = errno;

    // Assert
    require(account && account->pw_uid == getuid() && account->pw_gid == getgid());
    require(getuid() == geteuid() && getgid() == getegid() && getgroups(0, nullptr) == 0);
    require(queried == 0 && info.st_uid == getuid() && info.st_gid == getgid());
    require(unchanged == 0 && forbidden == -1 && error == 1);
    require(getpgid(0) == getpid() && setpgid(0, 0) == 0 && kill(getpid(), 0) == 0);
    require(close(fd) == 0 && unlink(child.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

void guest_iconv_retries_a_multibyte_character_after_insufficient_output() {
    // Arrange
    auto converter = iconv_open("UTF-8", "UTF-8");
    require(converter != reinterpret_cast<bionic_iconv_t>(-1));
    char input[]{static_cast<char>(0xc3), static_cast<char>(0xa9)};
    char output[2]{};
    char* read = input;
    char* write = output;
    size_t left = sizeof(input), capacity = 1;

    // Act
    const auto short_result = iconv(converter, &read, &left, &write, &capacity);
    const auto short_error = errno;
    const bool unchanged = read == input && left == sizeof(input) && write == output;
    capacity = sizeof(output);
    const auto complete = iconv(converter, &read, &left, &write, &capacity);

    // Assert
    require(short_result == static_cast<size_t>(-1) && short_error == 7 && unchanged);
    require(complete == 0 && left == 0 && capacity == 0);
    require(std::memcmp(input, output, sizeof(input)) == 0);
    require(iconv_close(converter) == 0 && *nl_langinfo(BIONIC_CODESET));
}

void guest_jdwp_resolver_functions_return_android_records() {
    // Arrange
    bionic_in_addr expected{};
    require(bionic_inet_aton("127.0.0.1", &expected) == 1);

    // Act
    const auto* host = bionic_gethostbyname("127.0.0.1");
    const auto address = bionic_inet_addr("127.0.0.1");

    // Assert
    require(host && host->h_addrtype == 2 && host->h_length == 4);
    require(host->h_addr_list && host->h_addr_list[0]);
    require(std::memcmp(host->h_addr_list[0], &expected.s_addr, 4) == 0);
    require(address == expected.s_addr && bionic_inet_addr("invalid") == UINT32_MAX);
    const auto* protocol = bionic_getprotobyname("tcp");
    require(protocol && protocol->p_proto == 6);
}

void guest_setvbuf_flushes_a_line_and_preserves_a_partial_line() {
    // Arrange
    auto* stream = bionic_tmpfile();
    require(stream);
    char storage[8]{};
    require(bionic_setvbuf(stream, storage, 1, sizeof(storage)) == 0);
    char result[4]{};
    const int fd = bionic_fileno(stream);

    // Act
    const auto written = bionic_fwrite("a\nb", 1, 3, stream);
    const auto visible = pread(fd, result, sizeof(result), 0);

    // Assert
    require(written == 3 && visible == 2 && std::string_view(result, 2) == "a\n");
    require(bionic_fflush(stream) == 0);
    require(pread(fd, result, sizeof(result), 0) == 3 && std::string_view(result, 3) == "a\nb");
    require(bionic_fclose(stream) == 0);
}

void guest_setbuf_delays_output_until_flush_and_close() {
    // Arrange
    auto* stream = bionic_tmpfile();
    require(stream);
    const int original = bionic_fileno(stream);
    const int retained = dup(original);
    require(retained >= 3);
    char storage[1024]{};
    bionic_setbuf(stream, storage);
    char result[4]{};

    // Act
    const auto first = bionic_fwrite("ab", 1, 2, stream);
    const auto logical = bionic_ftell(stream);
    const auto before_flush = pread(retained, result, 2, 0);
    const int flushed = bionic_fflush(nullptr);
    const auto second = bionic_fwrite("cd", 1, 2, stream);
    const int closed = bionic_fclose(stream);
    const auto after_close = pread(retained, result, 4, 0);

    // Assert
    require(first == 2 && logical == 2 && before_flush == 0 && flushed == 0);
    require(second == 2 && closed == 0 && after_close == 4);
    require(std::string_view(result, sizeof(result)) == "abcd");
    require(close(retained) == 0);
}

void guest_pidfd_becomes_readable_when_its_process_exits() {
    // Arrange
    wchar_t directory[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(directory, MAX_PATH);
    require(length && length < MAX_PATH);
    const auto executable = std::wstring(directory, length) + L"\\cmd.exe";
    wchar_t command[] = L"cmd.exe /d /c exit 7";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    require(CreateProcessW(executable.c_str(), command, nullptr, nullptr, FALSE,
        CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child));
    const int fd = pidfd_open(static_cast<int>(child.dwProcessId), PIDFD_NONBLOCK);
    require(fd >= 3);
    pollfd status{fd, POLLIN, 0};

    // Act
    const int before = poll(&status, 1, 0);
    bionic_siginfo_t info{};
    const int pending = waitid(P_PIDFD, fd, &info, WEXITED | WNOHANG);
    const int pending_signal = info.si_signo;
    int exit_status = -1;
    const int child_pending = waitpid(static_cast<int>(child.dwProcessId), &exit_status, WNOHANG);
    const int pending_status = exit_status;
    const auto resumed = ResumeThread(child.hThread);
    const int after = poll(&status, 1, 5000);
    const int flags = fcntl(fd, F_GETFD);
    const int peeked = waitid(P_PIDFD, fd, &info, WEXITED | WNOWAIT);
    uint32_t details[3]{};
    std::memcpy(details, reinterpret_cast<const char*>(&info) + offsetof(bionic_siginfo_t, si_addr),
                sizeof(details));
    const int reaped = waitpid(static_cast<int>(child.dwProcessId), &exit_status, 0);
    const int repeated = waitid(P_PIDFD, fd, &info, WEXITED);
    const int repeat_error = errno;

    // Assert
    require(before == 0 && resumed != DWORD(-1));
    require(after == 1 && (status.revents & POLLIN) && (flags & FD_CLOEXEC));
    require(pending == 0 && pending_signal == 0 && peeked == 0);
    require(child_pending == 0 && pending_status == -1);
    require(reaped == static_cast<int>(child.dwProcessId) && exit_status == (7 << 8));
    require(info.si_signo == 17 && info.si_code == 1 && details[0] == child.dwProcessId && details[2] == 7);
    require(repeated == -1 && repeat_error == 10);
    require(close(fd) == 0);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
}

void guest_select_reports_pipe_readiness() {
    // Arrange
    int ends[2]{};
    require(pipe(ends) == 0);
    require(write(ends[1], "x", 1) == 1);
    bionic_fd_set reads{};
    __FD_SET_chk(ends[0], &reads, sizeof(reads));
    __FD_SET_chk(ends[1], &reads, sizeof(reads));
    bionic_timeval timeout{};

    // Act
    const int selected = bionic_select(ends[1] + 1, &reads, nullptr, nullptr, &timeout);

    // Assert
    require(selected == 1 && __FD_ISSET_chk(ends[0], &reads, sizeof(reads)));
    require(!__FD_ISSET_chk(ends[1], &reads, sizeof(reads)));
    require(close(ends[0]) == 0 && close(ends[1]) == 0);
}

} // namespace

static void guest_fd_tag_belongs_to_the_descriptor() {
    // Arrange
    int ends[2]{};
    require(pipe(ends) == 0);
    const auto tag = android_fdsan_create_owner_tag(16, 0x123);

    // Act
    android_fdsan_exchange_owner_tag(ends[0], 0, tag);
    const int copy = dup(ends[0]);

    // Assert
    require(copy >= 0 && android_fdsan_get_owner_tag(copy) == 0);
    require(android_fdsan_get_owner_tag(ends[0]) == tag);
    require(tag == 0x1000000000000123);
    require(android_fdsan_close_with_tag(ends[0], tag) == 0);
    require(close(copy) == 0 && close(ends[1]) == 0);
}

static void guest_fnmatch_applies_character_classes_and_path_rules() {
    // Arrange
    constexpr int flags = FNM_PATHNAME | FNM_PERIOD;

    // Act and assert
    require(fnmatch("log/[[:digit:]]*.txt", "log/3today.txt", flags) == 0);
    require(fnmatch("log/*", "log/.secret", flags) == FNM_NOMATCH);
    require(fnmatch("log/*", "log/dir/file", flags) == FNM_NOMATCH);
    require(fnmatch("*.TXT", "record.txt", FNM_CASEFOLD) == 0);
}

static void guest_terminal_attributes_distinguish_pipes_and_consoles() {
    struct termios attributes{};
    int fds[2]{};
    require(pipe(fds) == 0);

    const int queried = tcgetattr(fds[0], &attributes);
    const int query_error = errno;
    const int configured = tcsetattr(fds[0], TCSANOW, &attributes);
    const int configuration_error = errno;

    require(queried == -1 && query_error == 25 && configured == -1 && configuration_error == 25);
    require(tcsetattr(fds[0], -1, &attributes) == -1 && errno == 22);
    require(tcflush(fds[0], TCIFLUSH) == -1 && errno == 25);
    require(tcflush(fds[0], -1) == -1 && errno == 22);
    require(tcsendbreak(fds[1], 0) == -1 && errno == 25);
    require(tcsendbreak(-1, 0) == -1 && errno == 9);
    require(close(fds[0]) == 0 && close(fds[1]) == 0);
    if (isatty(0)) {
        require(tcgetattr(0, &attributes) == 0);
        require(tcsetattr(0, TCSANOW, &attributes) == 0);
    }
}

static void guest_inotify_reports_directory_events_and_removal() {
    const auto directory = create_test_directory();
    const auto path = directory + "/watched";
    const int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    require(fd >= 3);
    const int wd = inotify_add_watch(fd, directory.c_str(), IN_CREATE | IN_ONLYDIR);
    require(wd > 0 && inotify_add_watch(fd, directory.c_str(), IN_CREATE) == wd);
    alignas(inotify_event) char bytes[256]{};
    require(read(fd, bytes, sizeof(bytes)) == -1 && errno == 11);
    const int created = open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    require(created >= 0 && close(created) == 0);
    pollfd item{fd, POLLIN, 0};

    const int ready = poll(&item, 1, 2000);
    const auto received = read(fd, bytes, sizeof(bytes));

    const auto* event = reinterpret_cast<const inotify_event*>(bytes);
    require(ready == 1 && received >= static_cast<int64_t>(sizeof(*event) + 8));
    require(event->wd == wd && event->mask == IN_CREATE && std::string_view(event->name) == "watched");
    require(inotify_rm_watch(fd, wd) == 0 && read(fd, bytes, sizeof(bytes)) == sizeof(*event));
    require(event->wd == wd && event->mask == IN_IGNORED && event->len == 0);
    require(close(fd) == 0 && bionic_remove(path.c_str()) == 0 && bionic_remove(directory.c_str()) == 0);
}

static void guest_timerfd_reports_expiration_and_rearms() {
    const int fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    require(fd >= 3);
    uint64_t count = 0;
    require(read(fd, &count, sizeof(count)) == -1 && errno == 11);
    const bionic_itimerspec timer{{0, 0}, {0, 1000000}};
    bionic_itimerspec previous{};
    pollfd item{fd, POLLIN, 0};

    const int armed = timerfd_settime(fd, 0, &timer, &previous);
    const int ready = poll(&item, 1, 1000);
    const auto received = read(fd, &count, sizeof(count));

    require(armed == 0 && previous.it_value.tv_nsec == 0);
    require(ready == 1 && (item.revents & POLLIN) && received == sizeof(count) && count == 1);
    require(timerfd_gettime(fd, &previous) == 0 && previous.it_value.tv_sec == 0 && previous.it_value.tv_nsec == 0);
    require(read(fd, &count, sizeof(count)) == -1 && errno == 11);
    require(close(fd) == 0);
}

static void guest_socketpair_moves_data_both_directions() {
    int fds[2]{-1, -1};
    require(bionic_socketpair(BIONIC_AF_UNIX,
        BIONIC_SOCK_STREAM | BIONIC_SOCK_CLOEXEC | BIONIC_SOCK_NONBLOCK, 0, fds) == 0);
    char first{}, second{};

    const auto sent_first = write(fds[0], "A", 1);
    const auto sent_second = write(fds[1], "B", 1);
    const auto read_first = read(fds[0], &first, 1);
    const auto read_second = read(fds[1], &second, 1);

    require(sent_first == 1 && sent_second == 1 && read_first == 1 && read_second == 1);
    require(first == 'B' && second == 'A');
    require((fcntl(fds[0], F_GETFD) & FD_CLOEXEC) && (fcntl(fds[1], F_GETFL) & O_NONBLOCK));
    require(close(fds[0]) == 0 && close(fds[1]) == 0);
}

static void guest_seqpacket_socketpair_preserves_messages_nonblocking() {
    int fds[2]{-1, -1};
    require(bionic_socketpair(BIONIC_AF_UNIX,
        BIONIC_SOCK_SEQPACKET | BIONIC_SOCK_CLOEXEC | BIONIC_SOCK_NONBLOCK,
        0, fds) == 0);
    const int initial_flags = fcntl(fds[0], F_GETFL);
    require(initial_flags >= 0 && (initial_flags & O_NONBLOCK));
    require(fcntl(fds[0], F_SETFL, initial_flags & ~O_NONBLOCK) == 0);
    require(fcntl(fds[0], F_SETFL, initial_flags) == 0);
    const char first[] = "down";
    const char second[] = "touch-move";
    require(write(fds[0], first, sizeof(first)) == sizeof(first));
    require(write(fds[0], second, sizeof(second)) == sizeof(second));

    char received[32]{};
    require(read(fds[1], received, sizeof(received)) == sizeof(first));
    require(std::string_view(received, sizeof(first)) == std::string_view(first, sizeof(first)));
    std::memset(received, 0, sizeof(received));
    require(read(fds[1], received, sizeof(received)) == sizeof(second));
    require(std::string_view(received, sizeof(second)) == std::string_view(second, sizeof(second)));
    require(read(fds[1], received, sizeof(received)) == -1 && errno == 11);

    int type = 0;
    bionic_socklen_t type_size = sizeof(type);
    require(bionic_getsockopt(fds[0], BIONIC_SOL_SOCKET, BIONIC_SO_TYPE,
                              &type, &type_size) == 0);
    require(type == BIONIC_SOCK_SEQPACKET && type_size == sizeof(type));
    require(close(fds[0]) == 0 && close(fds[1]) == 0);
}

static void guest_network_resolver_uses_the_default_network_only() {
    bionic_addrinfo hints{};
    hints.ai_flags = BIONIC_AI_NUMERICHOST;
    hints.ai_family = BIONIC_AF_INET;
    bionic_addrinfo* addresses = nullptr;
    require(android_getaddrinfofornet("127.0.0.1", nullptr, &hints, 0, 0, &addresses) == 0);
    require(addresses && addresses->ai_family == BIONIC_AF_INET);
    bionic_freeaddrinfo(addresses);
    require(android_getaddrinfofornet("127.0.0.1", nullptr, &hints, 1, 0, &addresses) == 11);
    require(!addresses && errno == 95);
}

static void guest_interface_names_resolve_to_windows_indices() {
    const auto loopback = bionic_if_nametoindex("loopback_0");
    require(loopback != 0 && if_nametoindex("lo") == loopback);
    require(if_nametoindex("winand-missing") == 0 && errno == 19);
    require(if_nametoindex("1234567890123456") == 0 && errno == 19);
}

static void guest_base64_encodes_padding_and_checks_capacity() {
    const unsigned char source[] = {0xff, 0xee, 0xdd};
    char output[5]{};

    require(b64_ntop(source, 3, output, sizeof(output)) == 4);
    require(std::string_view(output) == "/+7d");
    require(b64_ntop(source, 2, output, sizeof(output)) == 4);
    require(std::string_view(output) == "/+4=");
    require(b64_ntop(source, 1, output, sizeof(output)) == 4);
    require(std::string_view(output) == "/w==");
    require(b64_ntop(source, 1, output, 4) == -1);
    require(b64_ntop(nullptr, 0, output, 1) == 0 && output[0] == 0);
}

static void guest_fortified_io_forwards_bounded_buffers() {
    const auto library = GetModuleHandleW(L"libbionic-win.dll");
    using Poll = int (BIONIC_CALL *)(pollfd*, nfds_t, int, size_t);
    using Send = int64_t (BIONIC_CALL *)(int, const void*, size_t, size_t, int,
                                         const bionic_sockaddr*, bionic_socklen_t);
    const auto checked_poll = reinterpret_cast<Poll>(GetProcAddress(library, "__poll_chk"));
    const auto checked_send = reinterpret_cast<Send>(GetProcAddress(library, "__sendto_chk"));
    require(checked_poll && checked_send);

    int fds[2]{};
    require(bionic_socketpair(BIONIC_AF_UNIX, BIONIC_SOCK_STREAM, 0, fds) == 0);
    pollfd item{fds[1], POLLIN, 0};

    require(checked_send(fds[0], "x", 1, 1, 0, nullptr, 0) == 1);
    require(checked_poll(&item, 1, 0, sizeof(item)) == 1);
    require(item.revents & POLLIN);
    require(close(fds[0]) == 0 && close(fds[1]) == 0);
}

static void guest_cpu_count_matches_mask_and_windows_topology() {
    const uint64_t mask[] = {0x8000000000000001, 0x70};

    require(__sched_cpucount(sizeof(mask), mask) == 5);
    require(__sched_cpucount(sizeof(mask[0]) + 1, mask) == 2);
    require(__sched_cpucount(0, nullptr) == 0);
    require(get_nprocs_conf() == static_cast<int>(GetMaximumProcessorCount(ALL_PROCESSOR_GROUPS)));
    require(get_nprocs() == static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)));
}

static void guest_ppoll_checks_ready_descriptors_and_invalid_timeouts() {
    int ends[2]{};
    require(pipe(ends) == 0 && write(ends[1], "x", 1) == 1);
    pollfd item{ends[0], POLLIN, 0};
    const bionic_timespec timeout{0, 0};
    const bionic_timespec invalid{0, 1000000000};

    const int ready = ppoll(&item, 1, &timeout, nullptr);
    const int rejected = ppoll(&item, 1, &invalid, nullptr);
    const int error = errno;

    require(ready == 1 && (item.revents & POLLIN) && rejected == -1 && error == 22);
    require(close(ends[0]) == 0 && close(ends[1]) == 0);
}

static void guest_umask_applies_to_new_files_only() {
    const auto root = create_test_directory();
    const auto masked = root + "/masked";
    const auto existing = root + "/existing";
    const int initial = open(existing.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0666);
    require(initial >= 0 && close(initial) == 0);
    const auto dll = GetModuleHandleW(L"libbionic-win.dll");
    const auto checked = reinterpret_cast<decltype(&umask)>(GetProcAddress(dll, "__umask_chk"));
    require(checked != nullptr);
    struct stat first{}, second{};

    const auto previous = checked(0222);
    const int created = open64(masked.c_str(), O_CREAT | O_EXCL | O_RDONLY, 0666);
    const int reopened = openat64(AT_FDCWD, existing.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0444);
    const auto used = umask(previous);

    require(used == 0222 && created >= 0 && reopened >= 0);
    require(fstat(created, &first) == 0 && !(first.st_mode & 0222));
    require(fstat(reopened, &second) == 0 && (second.st_mode & 0222));
    require(close(created) == 0 && close(reopened) == 0);
    require(bionic_remove(masked.c_str()) == 0 && bionic_remove(existing.c_str()) == 0);
    require(bionic_remove(root.c_str()) == 0);
}

static void guest_process_and_mount_apis_report_unsupported_operations() {
    char program[] = "/system/bin/fixture";
    char* arguments[] = {program, nullptr};
    require(execvp("", arguments) == -1 && errno == 2);
    require(execvp(program, arguments) == -1 && errno == 38);
    require(vfork() == -1 && errno == 38);
    require(mount(nullptr, "/mnt", "incremental-fs", 0, nullptr) == -1 && errno == 95);
}

static int BIONIC_CALL guest_clone_entry(void*) {
    std::abort();
}

static void guest_mkfifo_reports_unsupported_without_creating_a_file() {
    // Arrange
    const auto directory = create_test_directory();
    const auto path = directory + "/fifo";

    // Act
    const int result = mkfifo(path.c_str(), 0600);
    const int error = errno;
    struct stat info{};
    const int found = stat(path.c_str(), &info);
    const int lookup_error = errno;

    // Assert
    require(result == -1 && error == 38);
    require(found == -1 && lookup_error == 2);
    require(rmdir(directory.c_str()) == 0);
}

static void guest_clone_reports_unsupported_process_creation() {
    constexpr int linux_sigchld = 17;
    alignas(16) char stack[256]{};
    require(clone(guest_clone_entry, stack + sizeof(stack), linux_sigchld, nullptr) == -1 &&
            errno == 38);
    require(clone(guest_clone_entry, nullptr, linux_sigchld, nullptr) == -1 && errno == 22);
}

static void guest_capabilities_report_empty_sets_and_reject_grants() {
    __user_cap_header_struct header{0, 0};
    __user_cap_data_struct words[] = {{1, 2, 3}, {4, 5, 6}};
    require(capget(&header, nullptr) == 0 && header.version == _LINUX_CAPABILITY_VERSION_3);
    header.version = _LINUX_CAPABILITY_VERSION_1;
    require(capget(&header, words) == 0 && words[0].effective == 0 && words[1].effective == 4);
    header.version = _LINUX_CAPABILITY_VERSION_3;
    require(capget(&header, words) == 0 && words[1].effective == 0);
    require(capset(&header, words) == 0);
    words[1].permitted = 1;
    require(capset(&header, words) == -1 && errno == 1);
}

static void guest_credentials_preserve_the_fixed_app_identity() {
    require(setresuid(getuid(), UINT32_MAX, getuid()) == 0);
    require(setresgid(UINT32_MAX, getgid(), getgid()) == 0);
    require(setresuid(0, UINT32_MAX, UINT32_MAX) == -1 && errno == 1);
    require(setresgid(UINT32_MAX, 0, UINT32_MAX) == -1 && errno == 1);
    const uint32_t group = getgid();
    require(setgroups(0, nullptr) == 0 && getgroups(0, nullptr) == 0);
    require(setgroups(1, &group) == -1 && errno == 1);
}

static void guest_setrlimit_reports_fixed_host_limits() {
    struct rlimit current{};
    require(getrlimit(RLIMIT_NOFILE, &current) == 0 && current.rlim_cur > 0);
    require(setrlimit(RLIMIT_NOFILE, &current) == 0);
    const struct rlimit64 reduced{current.rlim_cur - 1, current.rlim_max};
    require(setrlimit64(RLIMIT_NOFILE, &reduced) == -1 && errno == 95);
    const struct rlimit invalid{current.rlim_max + 1, current.rlim_max};
    require(setrlimit(RLIMIT_NOFILE, &invalid) == -1 && errno == 22);
}

static void guest_bind_mount_routes_reads_until_detached() {
    const auto root = create_test_directory();
    const auto source = root + "/source";
    const auto target = root + "/target";
    const auto marker = source + "/marker";
    const auto alias = target + "/marker";
    require(mkdir(source.c_str(), 0700) == 0 && mkdir(target.c_str(), 0700) == 0);
    const int original = open(marker.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    require(original >= 0 && write(original, "B", 1) == 1 && close(original) == 0);

    const int mounted = mount(source.c_str(), target.c_str(), nullptr, MS_BIND, nullptr);
    const int fd = open(alias.c_str(), O_RDONLY);
    const int detached = umount2(target.c_str(), MNT_DETACH);

    require(mounted == 0 && fd >= 0 && detached == 0);
    char value{};
    require(open(alias.c_str(), O_RDONLY) == -1 && errno == 2);
    require(read(fd, &value, 1) == 1 && value == 'B' && close(fd) == 0);
    require(bionic_remove(marker.c_str()) == 0 && bionic_remove(source.c_str()) == 0);
    require(bionic_remove(target.c_str()) == 0 && bionic_remove(root.c_str()) == 0);
}

static void guest_mknod_creates_regular_files_exclusively() {
    const auto root = create_test_directory();
    const auto file = root + "/node";
    const auto fifo = root + "/fifo";
    struct stat info{};

    const int created = mknod(file.c_str(), S_IFREG | 0444, 0);
    const int metadata = stat(file.c_str(), &info);
    const int duplicate = mknod(file.c_str(), 0666, 0);
    const int duplicate_error = errno;

    require(created == 0 && metadata == 0 && S_ISREG(info.st_mode) && !(info.st_mode & 0222));
    require(info.st_size == 0 && duplicate == -1 && duplicate_error == 17);
    require(mknod(fifo.c_str(), S_IFIFO | 0600, 0) == -1 && errno == 95);
    require(bionic_remove(file.c_str()) == 0 && bionic_remove(root.c_str()) == 0);
}

static void guest_statx_returns_basic_descriptor_metadata() {
    const int fd = memfd_create("statx", 0);
    require(fd >= 3 && ftruncate(fd, 17) == 0);
    struct statx entry{};
    struct stat baseline{};
    require(fstat(fd, &baseline) == 0);

    const int result = statx(fd, "", AT_EMPTY_PATH, STATX_SIZE | STATX_BTIME, &entry);

    require(result == 0 && entry.stx_mask == STATX_BASIC_STATS && entry.stx_size == 17);
    require(entry.stx_ino == baseline.st_ino && entry.stx_mode == baseline.st_mode);
    require(statx(fd, "", AT_EMPTY_PATH, STATX__RESERVED, &entry) == -1 && errno == 22);
    require(close(fd) == 0);
}

static void guest_sysinfo_reports_windows_uptime_and_memory() {
    struct sysinfo info{};
    const auto before = GetTickCount64() / 1000;

    const int result = sysinfo(&info);

    require(result == 0 && info.totalram >= info.freeram && info.totalram > 0);
    require(info.uptime >= static_cast<int64_t>(before) && info.mem_unit == 1 && info.procs > 0);
}

static void guest_memfd_shares_bytes_between_descriptor_and_mapping() {
    constexpr size_t page = 4096;
    const int fd = memfd_create("fixture", MFD_CLOEXEC);
    require(fd >= 3);
    require(ftruncate(fd, page) == 0);
    auto* memory = static_cast<char*>(mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    require(memory != MAP_FAILED);

    const auto written = pwrite(fd, "A", 1, 0);
    const auto byte = memory[0];
    const int flags = fcntl(fd, F_GETFD);
    const int closed = close(fd);

    require(written == 1 && byte == 'A' && (flags & FD_CLOEXEC));
    require(closed == 0 && memory[0] == 'A' && munmap(memory, page) == 0);
}

static void guest_memfd_supports_dual_writable_and_executable_views() {
    constexpr size_t page = 4096;
    const int fd = memfd_create("jit-code-cache", MFD_CLOEXEC);
    require(fd >= 3 && ftruncate(fd, page) == 0);
    auto* writable = static_cast<unsigned char*>(mmap(
        nullptr, page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED);
    writable[0] = 0xc3;  // RET

    auto* executable = static_cast<unsigned char*>(mmap(
        nullptr, page, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(executable != MAP_FAILED);
    const bool aliases_share_data = executable[0] == 0xc3;
    MEMORY_BASIC_INFORMATION protection{};
    const bool source_is_non_executable =
        VirtualQuery(executable, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READONLY;

    const int executable_unmapped = munmap(executable, page);
    const int writable_unmapped = munmap(writable, page);
    const int closed = close(fd);

    require(aliases_share_data && source_is_non_executable);
    require(executable_unmapped == 0 && writable_unmapped == 0 && closed == 0);
}

static void guest_memfd_fixed_tail_remap_splits_shared_view() {
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const size_t granularity = system.dwAllocationGranularity;
    const int fd = memfd_create("jit-fixed-tail", MFD_CLOEXEC);
    require(fd >= 3 && ftruncate(fd, static_cast<int64_t>(granularity * 2)) == 0);
    auto* writable = static_cast<unsigned char*>(mmap(
        nullptr, granularity * 2, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* data_view = static_cast<unsigned char*>(mmap(
        nullptr, granularity * 2, PROT_READ, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && data_view != MAP_FAILED);
    writable[granularity] = 0xc3;

    auto* code_view = static_cast<unsigned char*>(mmap(
        data_view + granularity, granularity, PROT_READ | PROT_EXEC,
        MAP_SHARED | MAP_FIXED, fd, static_cast<int64_t>(granularity)));
    require(code_view == data_view + granularity);
    MEMORY_BASIC_INFORMATION protection{};
    const bool source_is_non_executable =
        VirtualQuery(code_view, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READONLY;
    const bool shares_written_code = code_view[0] == 0xc3;

    const int code_unmapped = munmap(code_view, granularity);
    const int data_unmapped = munmap(data_view, granularity);
    const int writer_unmapped = munmap(writable, granularity * 2);
    const int closed = close(fd);
    require(source_is_non_executable && shares_written_code);
    require(code_unmapped == 0 && data_unmapped == 0 && writer_unmapped == 0 && closed == 0);
}

static void guest_ftruncate_defers_shrink_until_shared_mapping_is_released() {
    constexpr size_t page = 4096;
    const auto directory = create_test_directory();
    const auto path = directory + "/mapped-truncate";
    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    require(fd >= 3 && ftruncate(fd, page) == 0);
    auto* memory = static_cast<char*>(mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    require(memory != MAP_FAILED);
    memory[page - 1] = 'Z';

    const int shortened = ftruncate(fd, 800);
    struct stat while_mapped{};
    const int active_size = fstat(fd, &while_mapped);
    const int unmapped = munmap(memory, page);
    struct stat after_unmap{};
    const int final_size = fstat(fd, &after_unmap);

    require(shortened == 0 && active_size == 0 && while_mapped.st_size == page);
    require(unmapped == 0 && final_size == 0 && after_unmap.st_size == 800);
    require(close(fd) == 0 && unlink(path.c_str()) == 0 && rmdir(directory.c_str()) == 0);
}

static void guest_munmap_trims_anonymous_mapping_tail() {
    constexpr size_t page = 4096;
    auto* memory = static_cast<char*>(mmap(nullptr, page * 3, PROT_READ | PROT_WRITE,
                                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(memory != MAP_FAILED);
    memory[0] = 'A';

    const int trim = munmap(memory + page, page * 2);
    const int tail_protect = mprotect(memory + page, page, PROT_READ);

    require(trim == 0 && tail_protect == -1 && memory[0] == 'A');
    require(munmap(memory, page) == 0);
}

static int BIONIC_CALL compare_tree_entries(const FTSENT** left, const FTSENT** right) {
    return std::strcmp((*left)->fts_name, (*right)->fts_name);
}

static void guest_fts_reports_sorted_children_and_skips_subtrees() {
    auto root = create_test_directory();
    const auto directory = root + "/a-directory";
    const auto file = root + "/z-file";
    const auto hidden = directory + "/hidden";
    require(mkdir(directory.c_str(), 0700) == 0);
    const int child_fd = open(hidden.c_str(), O_CREAT | O_WRONLY, 0600);
    const int file_fd = open(file.c_str(), O_CREAT | O_WRONLY, 0600);
    require(child_fd >= 0 && file_fd >= 0);
    require(close(child_fd) == 0 && close(file_fd) == 0);
    char* paths[] = {root.data(), nullptr};

    FTS* tree = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, compare_tree_entries);
    require(tree != nullptr);
    auto* entry = fts_read(tree);
    require(entry && entry->fts_info == FTS_D && entry->fts_level == 0);
    const auto* children = fts_children(tree, 0);
    require(children && std::string_view(children->fts_name) == "a-directory");
    entry = fts_read(tree);
    require(entry && entry->fts_info == FTS_D && entry->fts_level == 1);
    require(fts_set(tree, entry, FTS_SKIP) == 0);
    entry = fts_read(tree);
    require(entry && entry->fts_info == FTS_DP && entry->fts_level == 1);
    entry = fts_read(tree);
    require(entry && entry->fts_info == FTS_F && std::string_view(entry->fts_name) == "z-file");
    entry = fts_read(tree);

    require(entry && entry->fts_info == FTS_DP && entry->fts_level == 0);
    require(fts_read(tree) == nullptr && errno == 0);
    require(fts_close(tree) == 0);
    require(bionic_remove(hidden.c_str()) == 0 && bionic_remove(file.c_str()) == 0);
    require(bionic_remove(directory.c_str()) == 0 && bionic_remove(root.c_str()) == 0);
}


static void guest_numeric_exports_use_android_lp64() {
    const auto dll = GetModuleHandleW(L"libbionic-win.dll");
    require(dll != nullptr);
    using Round = int64_t (BIONIC_CALL *)(float);
    using Scale = double (BIONIC_CALL *)(double, int);
    const auto round = reinterpret_cast<Round>(GetProcAddress(dll, "lroundf"));
    const auto scale = reinterpret_cast<Scale>(GetProcAddress(dll, "ldexp"));
    require(round != nullptr && scale != nullptr);
    unsigned short state[3]{};

    const auto first = nrand48(state);
    const auto second = nrand48(state);

    require(first == 0 && second == 2116118);
    require(round(4294967296.0f) == INT64_C(4294967296));
    require(scale(1.5, 3) == 12.0);
}

static void guest_inet_converts_legacy_ipv4_and_strict_ipv6() {
    bionic_in_addr ipv4{};
    unsigned char ipv6[16]{};
    char text[46]{};

    const int legacy = bionic_inet_aton("0177.0x1", &ipv4);
    const int strict = bionic_inet_pton(BIONIC_AF_INET6, "2001:db8::1", ipv6);
    const auto* rendered = bionic_inet_ntop(BIONIC_AF_INET6, ipv6, text, sizeof(text));

    require(legacy == 1 && std::string_view(bionic_inet_ntoa(ipv4)) == "127.0.0.1");
    require(strict == 1 && rendered == text && std::string_view(text) == "2001:db8::1");
    require(bionic_inet_pton(BIONIC_AF_INET, "127.1", &ipv4) == 0);
    require(bionic_inet_aton("4294967296", &ipv4) == 0);
    require(bionic_inet_ntop(BIONIC_AF_INET6, ipv6, text, 4) == nullptr && errno == 28);
}

static void guest_utimes_sets_microsecond_timestamps() {
    const auto root = create_test_directory();
    auto path = root + "/utimes-XXXXXX";
    const int fd = mkstemp(path.data());
    require(fd >= 3);
    const bionic_timeval times[] = {{1700000000, 123456}, {1700000001, 654321}};
    const bionic_timeval invalid[] = {{1700000000, -1}, {1700000001, 0}};
    struct stat metadata{};

    const int updated = utimes(path.c_str(), times);
    const int read = fstat(fd, &metadata);
    const int rejected = utimes(path.c_str(), invalid);
    const int error = errno;

    require(updated == 0 && read == 0 && rejected == -1 && error == 22);
    require(metadata.st_atim.tv_sec == times[0].tv_sec && metadata.st_atim.tv_nsec == 123456000);
    require(metadata.st_mtim.tv_sec == times[1].tv_sec && metadata.st_mtim.tv_nsec == 654321000);
    require(close(fd) == 0 && bionic_remove(path.c_str()) == 0 && bionic_remove(root.c_str()) == 0);
}

static void guest_xattrs_persist_and_preserve_case() {
    const auto root = create_test_directory();
    auto path = root + "/xattr-XXXXXX";
    const int fd = mkstemp(path.data());
    require(fd >= 3);
    constexpr char payload[] = {'A', '\0', 'B'};

    const int create = setxattr(path.c_str(), "user.Name", payload, sizeof(payload), XATTR_CREATE);
    const int duplicate = fsetxattr(fd, "user.Name", payload, sizeof(payload), XATTR_CREATE);
    const int duplicate_error = errno;
    char buffer[sizeof(payload)]{};
    const auto query = fgetxattr(fd, "user.Name", nullptr, 0);
    const auto read = lgetxattr(path.c_str(), "user.Name", buffer, sizeof(buffer));
    const auto missing = getxattr(path.c_str(), "user.name", nullptr, 0);
    const int missing_error = errno;
    const int replace = lsetxattr(path.c_str(), "user.Name", nullptr, 0, XATTR_REPLACE);

    require(create == 0 && duplicate == -1 && duplicate_error == 17);
    require(query == sizeof(payload) && read == sizeof(payload));
    require(std::memcmp(buffer, payload, sizeof(payload)) == 0);
    require(missing == -1 && missing_error == 61);
    require(replace == 0 && fgetxattr(fd, "user.Name", nullptr, 0) == 0);
    require(close(fd) == 0 && bionic_remove(path.c_str()) == 0 && bionic_remove(root.c_str()) == 0);
}


static void guest_stdio_locking_mode_and_explicit_lock() {
    auto* stream = bionic_tmpfile();
    require(stream != nullptr);
    require(__fsetlocking(stream, FSETLOCKING_QUERY) == FSETLOCKING_INTERNAL);

    const int previous = __fsetlocking(stream, FSETLOCKING_BYCALLER);
    bionic_flockfile(stream);
    const int recursive_lock = bionic_ftrylockfile(stream);
    require(recursive_lock == 0);
    bionic_funlockfile(stream);
    const int written = bionic_fputc('A', stream);
    bionic_funlockfile(stream);

    require(previous == FSETLOCKING_INTERNAL && written == 'A');
    require(__fsetlocking(stream, FSETLOCKING_INTERNAL) == FSETLOCKING_BYCALLER);
    require(bionic_fclose(stream) == 0);
}

static void guest_rewind_clears_eof_and_restores_position() {
    auto* stream = bionic_tmpfile();
    require(stream != nullptr);
    require(bionic_fputs("A", stream) >= 0);
    require(bionic_fseek(stream, 0, SEEK_END) == 0);
    require(bionic_fgetc(stream) == -1 && bionic_feof(stream));

    bionic_rewind(stream);

    require(!bionic_feof(stream) && bionic_fgetc(stream) == 'A');
    require(bionic_fclose(stream) == 0);
}

static int BIONIC_CALL compare_guest_ints(const void* lhs, const void* rhs) {
    const int left = *static_cast<const int*>(lhs);
    const int right = *static_cast<const int*>(rhs);
    return (left > right) - (left < right);
}

static void guest_qsort_calls_sysv_comparator() {
    int values[] = {4, -1, 3, 3, 0};

    bionic_qsort(values, std::size(values), sizeof(int), compare_guest_ints);

    require(values[0] == -1 && values[1] == 0 && values[2] == 3 && values[3] == 3 && values[4] == 4);
}

static void guest_bsearch_uses_the_sysv_comparator() {
    const auto library = GetModuleHandleW(L"libbionic-win.dll");
    require(library != nullptr);
    using Search = void* (BIONIC_CALL *)(const void*, const void*, size_t, size_t, bionic_compare_fn);
    const auto search = reinterpret_cast<Search>(GetProcAddress(library, "bsearch"));
    require(search != nullptr);
    const int values[] = {-4, 0, 3, 19};
    const int key = 3;
    const int absent = 4;

    const auto* match = search(&key, values, std::size(values), sizeof(int), compare_guest_ints);
    const auto* miss = search(&absent, values, std::size(values), sizeof(int), compare_guest_ints);

    require(match == &values[2] && miss == nullptr);
}

static void guest_fscanf_preserves_the_first_unmatched_character() {
    auto* stream = bionic_tmpfile();
    require(stream != nullptr);
    require(bionic_fputs(" -42 123X", stream) >= 0);
    require(bionic_fseek(stream, 0, SEEK_SET) == 0);

    int number = 0;
    unsigned part = 0;
    const int count = bionic_fscanf(stream, "%d %2u", &number, &part);

    require(count == 2 && number == -42 && part == 12);
    require(bionic_fgetc(stream) == '3');
    require(bionic_fscanf(stream, "%d", &number) == 0);
    require(bionic_fgetc(stream) == 'X');
    require(bionic_fscanf(stream, "%d", &number) == -1);
    require(bionic_fclose(stream) == 0);
}

static void guest_identity_lookups_use_caller_owned_storage() {
    passwd account{}, *user = nullptr;
    group primary{}, *group_result = nullptr;
    char user_buffer[64]{};
    char group_buffer[65]{};
    char hostname[256]{};

    const int user_status = getpwuid_r(getuid(), &account, user_buffer, sizeof(user_buffer), &user);
    const int group_status = getgrnam_r("u0_a0", &primary, group_buffer + 1,
                                      sizeof(group_buffer) - 1, &group_result);
    const int host_status = bionic_gethostname(hostname, sizeof(hostname));

    require(user_status == 0 && user == &account && account.pw_name == user_buffer);
    require(std::string_view(account.pw_name) == "u0_a0");
    require(group_status == 0 && group_result == &primary && primary.gr_gid == getgid());
    require(primary.gr_mem && !primary.gr_mem[0] &&
            reinterpret_cast<uintptr_t>(primary.gr_mem) % alignof(char*) == 0);
    require(host_status == 0 && hostname[0] != '\0');
    require(getgrgid_r(getgid(), &primary, group_buffer, 1, &group_result) == 34 && !group_result);
    require(getpwnam_r("missing-user", &account, user_buffer, sizeof(user_buffer), &user) == 0 && !user);
}

static void guest_mount_table_reentrant_read_preserves_prior_records() {
    auto* stream = bionic_tmpfile();
    require(stream != nullptr);
    require(bionic_fputs("one /first\\040path tmpfs rw 0 0\ntwo /second tmpfs ro 1 2\n", stream) == 0);
    require(bionic_fseek(stream, 0, SEEK_SET) == 0);
    mntent first{}, second{};
    char first_buffer[64]{}, second_buffer[64]{};

    const auto* first_result = getmntent_r(stream, &first, first_buffer, sizeof(first_buffer));
    const auto* second_result = getmntent_r(stream, &second, second_buffer, sizeof(second_buffer));

    require(first_result == &first && std::string_view(first.mnt_dir) == "/first path");
    require(second_result == &second && std::string_view(second.mnt_fsname) == "two");
    require(second.mnt_freq == 1 && second.mnt_passno == 2 && endmntent(stream) == 1);
}

static void guest_mount_table_decodes_escaped_fields() {
    // Arrange
    auto* stream = bionic_tmpfile();
    require(stream);
    require(bionic_fputs("# ignored\n/dev/example /dir\\040name ext4 rw 1 2\n", stream) == 0);
    require(bionic_fseek(stream, 0, SEEK_SET) == 0);

    // Act
    const auto* entry = getmntent(stream);

    // Assert
    require(entry && std::string_view(entry->mnt_dir) == "/dir name");
    require(std::string_view(entry->mnt_type) == "ext4" && entry->mnt_freq == 1 && entry->mnt_passno == 2);
    require(getmntent(stream) == nullptr && endmntent(stream) == 1);
}

void run_vfs_io_tests() {
    guest_statx_returns_basic_descriptor_metadata();
    guest_mknod_creates_regular_files_exclusively();
    guest_process_and_mount_apis_report_unsupported_operations();
    guest_mkfifo_reports_unsupported_without_creating_a_file();
    guest_clone_reports_unsupported_process_creation();
    guest_credentials_preserve_the_fixed_app_identity();
    guest_capabilities_report_empty_sets_and_reject_grants();
    guest_setrlimit_reports_fixed_host_limits();
    guest_bind_mount_routes_reads_until_detached();
    guest_umask_applies_to_new_files_only();
    guest_base64_encodes_padding_and_checks_capacity();
    guest_interface_names_resolve_to_windows_indices();
    guest_network_resolver_uses_the_default_network_only();
    guest_fortified_io_forwards_bounded_buffers();
    guest_cpu_count_matches_mask_and_windows_topology();
    guest_ppoll_checks_ready_descriptors_and_invalid_timeouts();
    guest_socketpair_moves_data_both_directions();
    guest_seqpacket_socketpair_preserves_messages_nonblocking();
    require(run_fixed_record_socket_test());
    guest_timerfd_reports_expiration_and_rearms();
    guest_inotify_reports_directory_events_and_removal();
    guest_terminal_attributes_distinguish_pipes_and_consoles();
    guest_sysinfo_reports_windows_uptime_and_memory();
    guest_memfd_shares_bytes_between_descriptor_and_mapping();
    guest_ftruncate_defers_shrink_until_shared_mapping_is_released();
    guest_munmap_trims_anonymous_mapping_tail();
    guest_fts_reports_sorted_children_and_skips_subtrees();
    guest_numeric_exports_use_android_lp64();
    guest_inet_converts_legacy_ipv4_and_strict_ipv6();
    guest_utimes_sets_microsecond_timestamps();
    guest_xattrs_persist_and_preserve_case();
    guest_stdio_locking_mode_and_explicit_lock();
    guest_rewind_clears_eof_and_restores_position();
    guest_qsort_calls_sysv_comparator();
    guest_bsearch_uses_the_sysv_comparator();
    guest_fscanf_preserves_the_first_unmatched_character();
    guest_identity_lookups_use_caller_owned_storage();
    guest_mount_table_reentrant_read_preserves_prior_records();
    guest_mount_table_decodes_escaped_fields();
    guest_fd_tag_belongs_to_the_descriptor();
    guest_fnmatch_applies_character_classes_and_path_rules();
    guest_select_reports_pipe_readiness();
    guest_pidfd_becomes_readable_when_its_process_exits();
    guest_iconv_retries_a_multibyte_character_after_insufficient_output();
    guest_jdwp_resolver_functions_return_android_records();
    guest_setvbuf_flushes_a_line_and_preserves_a_partial_line();
    guest_setbuf_delays_output_until_flush_and_close();
    nftw_visits_children_before_directories_and_propagates_stop();
    guest_credentials_match_file_ownership_and_local_process_group();
    prctl_names_guest_anonymous_mappings_in_proc_maps();
    guest_symlink_reports_its_relative_target_and_follows_it();
    process_memory_read_gathers_vectors_and_stops_at_invalid_memory();
    temporary_stream_supports_readback_and_closes_its_descriptor();
    sendfile_preserves_explicit_offset_and_reports_partial_pipe_writes();
    splice_copies_file_data_to_a_pipe_at_an_explicit_offset();
    file_mode_updates_are_visible_by_path_and_descriptor();
    file_allocation_preserves_data_and_descriptor_offset();
    duplicated_disk_descriptors_share_the_file_offset();
    null_device_discards_writes_and_returns_eof();
    random_devices_fill_requested_buffers();
    binder_devices_are_visible_to_access_checks();
    proc_maps_describes_committed_memory();
    proc_cmdline_ends_with_nul();
    proc_exe_readlink_writes_only_target_bytes();
    fcntl_duplicates_at_lowest_requested_slot();
    dup3_replaces_destination_and_sets_its_flag();
    guest_descriptor_syscalls_dispatch_to_the_guest_table();
    raw_guest_syscalls_return_negative_errno_without_changing_libc_errno();
    raw_guest_readlink_syscalls_use_the_guest_executable_path();
    guest_fmemopen_reads_and_appends_in_caller_buffer();
    guest_malloc_info_writes_allocator_statistics();
    guest_malloc_iterate_reports_live_allocations();
    guest_search_tree_preserves_keys_and_deletes_root();
    stat_reports_same_identity_by_path_and_descriptor();
    fstatat_resolves_relative_path_against_directory();
    vfs_mutations_preserve_open_file_after_unlink();
    directory_relative_rename_noreplace_preserves_existing_entry();
    large_file_open_variants_share_the_vfs_and_truncate();
    nofollow_rejects_proc_links_and_accepts_regular_entries();
    guest_stream_reads_partial_items_and_seek_clears_eof();
    fortified_io_uses_guest_streams_and_positioned_io();
    guest_stream_line_reads_and_pushback_share_position();
    guest_wide_streams_round_trip_supplementary_characters();
    dynamic_line_reads_preserve_binary_data_and_grow();
    fdopen_preserves_offset_and_applies_append_to_duplicates();
    terminal_query_distinguishes_virtual_devices_from_invalid_fds();
    numeric_address_lookup_uses_android_ipv6_layout();
    interface_addresses_use_android_socket_families();
    resolver_builds_queries_and_rejects_small_buffers();
    ancillary_headers_reject_truncated_and_overflowing_lengths();
    temporary_vfs_entries_preserve_suffix_and_are_canonicalized();
    pathconf_reports_vfs_limits_and_distinguishes_indeterminate_values();
    guest_hard_links_share_identity_and_flock_follows_duplicates();
    positioned_io_and_truncation_preserve_shared_offset();
    access_checks_virtual_file_permissions();
    faccessat_resolves_relative_disk_files();
    virtual_directory_rewinds_and_owns_descriptor();
    disk_directory_lists_executable_with_file_identity();
    anonymous_mapping_tracks_guest_page_protections();
    anonymous_mapping_can_unmap_a_prefix_and_keep_the_tail();
    anonymous_mapping_preserves_per_range_protections_when_trimmed_and_grown();
    anonymous_mremap_rejects_unreadable_source_ranges();
    mapping_residency_reports_locked_pages();
    memory_advice_zeroes_only_the_selected_anonymous_pages();
    guest_memfd_supports_dual_writable_and_executable_views();
    guest_memfd_fixed_tail_remap_splits_shared_view();
    remapping_preserves_contents_and_supports_shrink_then_regrow();
    private_file_mapping_survives_close_and_preserves_file_contents();
    fixed_private_file_mapping_replaces_pages_inside_an_anonymous_reservation();
    ashmem_views_share_pages_after_descriptors_close();
    ashmem_protection_mask_limits_new_views();
    binder_descriptor_supports_driver_initialization();
    guest_working_directory_controls_relative_paths();
    drives_directory_lists_windows_drive_letters();
    nonblocking_pipe_tracks_duplicated_writer_lifetime();
    pipe_reports_broken_write_after_reader_closes();
    eventfd_wakes_poll_and_shares_semaphore_count();
    poll_reports_pipe_data_hangup_and_invalid_descriptors();
    loopback_socket_integrates_with_guest_descriptors();
    epoll_rearms_oneshot_registration_and_preserves_guest_data();
    epoll_registers_guest_socketpair_for_display_event_delivery();
    raw_guest_epoll_observes_eventfd_readiness();
    epoll_keeps_registration_until_last_duplicate_closes();
    udp_reports_source_address_and_discards_truncated_tail();
    ipv6_message_io_scatters_data_and_marks_truncation();
    vector_io_gathers_and_scatters_a_single_pipe_transfer();
    positioned_vector_io_leaves_sequential_offset_unchanged();
    scandirat_filters_and_sorts_virtual_directory_entries();
    seekdir_restores_cookie_for_reentrant_read();
    proc_maps_reports_file_view_offset_and_identity();
    proc_cmdline_includes_selected_art_gc_mode();
    guest_entropy_apis_validate_flags_and_lengths();
    statvfs_reports_the_same_disk_by_path_and_descriptor();
    statfs_identifies_proc_pipe_and_disk_filesystems();
    timestamp_updates_preserve_omitted_fields();
}
