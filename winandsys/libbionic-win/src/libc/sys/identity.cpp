#include "libc/bionic_config.h"
#include "libc/pwd.h"
#include "libc/grp.h"
#include "libc/signal.h"
#include "libc/sys/capability.h"
#include "libc/unistd.h"
#include <cstring>

#include "libc/errno.h"

namespace {

constexpr uint32_t guest_app_id = 10000;
struct Account { const char* name; uint32_t id; };
constexpr Account accounts[] = {{"root", 0}, {"system", 1000}, {"shell", 2000}, {"u0_a0", guest_app_id}};

static_assert(sizeof(passwd) == 48 && sizeof(group) == 32);

const Account* find_account(const char* name) {
    if (name) {
        for (const auto& account : accounts)
            if (std::strcmp(name, account.name) == 0) return &account;
    }
    return nullptr;
}

const Account* find_account(uint32_t id) {
    for (const auto& account : accounts)
        if (id == account.id) return &account;
    return nullptr;
}

int describe(const Account* account, passwd* entry, char* buffer, size_t size, passwd** result) {
    if (!result) return 22;
    *result = nullptr;
    if (!account) return 0;
    if (!entry || !buffer) return 22;
    constexpr char directory[] = "/", shell[] = "/system/bin/sh";
    const size_t name_size = std::strlen(account->name) + 1;
    if (size < name_size + sizeof(directory) + sizeof(shell)) return 34;
    auto* home = buffer + name_size;
    auto* command = home + sizeof(directory);
    std::memcpy(buffer, account->name, name_size);
    std::memcpy(home, directory, sizeof(directory));
    std::memcpy(command, shell, sizeof(shell));
    *entry = {buffer, nullptr, account->id, account->id, nullptr, home, command};
    *result = entry;
    return 0;
}

int describe(const Account* account, group* entry, char* buffer, size_t size, group** result) {
    if (!result) return 22;
    *result = nullptr;
    if (!account) return 0;
    if (!entry || !buffer) return 22;
    const auto padding = -reinterpret_cast<uintptr_t>(buffer) & (alignof(char*) - 1);
    const auto name_size = std::strlen(account->name) + 1;
    if (size < padding + sizeof(char*) + name_size) return 34;
    auto** members = reinterpret_cast<char**>(buffer + padding);
    char* name = buffer + padding + sizeof(char*);
    *members = nullptr;
    std::memcpy(name, account->name, name_size);
    *entry = {name, nullptr, account->id, members};
    *result = entry;
    return 0;
}

template<typename Entry>
Entry* describe_account(const Account* account) {
    thread_local Entry entry{};
    thread_local char buffer[64];
    Entry* result = nullptr;
    describe(account, &entry, buffer, sizeof(buffer), &result);
    return result;
}

int fail(int error) {
    errno = error;
    return -1;
}

unsigned capability_words(cap_user_header_t header) {
    switch (header->version) {
    case _LINUX_CAPABILITY_VERSION_1: return 1;
    case _LINUX_CAPABILITY_VERSION_2:
    case _LINUX_CAPABILITY_VERSION_3: return 2;
    default:
        header->version = _LINUX_CAPABILITY_VERSION_3;
        return 0;
    }
}

} // namespace

int capget(cap_user_header_t header, cap_user_data_t data) {
    if (!header) return fail(14);
    const unsigned words = capability_words(header);
    if (!data) return 0;
    if (!words || header->pid < 0) return fail(22);
    if (header->pid != 0 && header->pid != gettid() && header->pid != getpid()) return fail(3);
    for (unsigned i = 0; i < words; ++i) data[i] = {};
    return 0;
}

int capset(cap_user_header_t header, const struct __user_cap_data_struct* data) {
    if (!header) return fail(14);
    const unsigned words = capability_words(header);
    if (!words || header->pid < 0) return fail(22);
    if (header->pid != 0 && header->pid != gettid()) return fail(1);
    if (!data) return fail(14);
    for (unsigned i = 0; i < words; ++i) {
        if (data[i].effective || data[i].permitted || data[i].inheritable) return fail(1);
    }
    return 0;
}

uint32_t getuid() { return bionic::exposure_config().uid; }
uint32_t geteuid() { return getuid(); }
uint32_t getgid() { return bionic::exposure_config().gid; }
uint32_t getegid() { return getgid(); }
int setuid(uint32_t uid) { return uid == getuid() ? 0 : fail(1); }
int setgid(uint32_t gid) { return gid == getgid() ? 0 : fail(1); }

int setresuid(uint32_t real, uint32_t effective, uint32_t saved) {
    const auto uid = getuid();
    return (real == uid || real == UINT32_MAX) &&
           (effective == uid || effective == UINT32_MAX) &&
           (saved == uid || saved == UINT32_MAX) ? 0 : fail(1);
}

int setresgid(uint32_t real, uint32_t effective, uint32_t saved) {
    const auto gid = getgid();
    return (real == gid || real == UINT32_MAX) &&
           (effective == gid || effective == UINT32_MAX) &&
           (saved == gid || saved == UINT32_MAX) ? 0 : fail(1);
}

int seteuid(uint32_t uid) { return setresuid(UINT32_MAX, uid, UINT32_MAX); }
int setegid(uint32_t gid) { return setresgid(UINT32_MAX, gid, UINT32_MAX); }
int setreuid(uint32_t real, uint32_t effective) {
    return setresuid(real, effective, UINT32_MAX);
}
int setregid(uint32_t real, uint32_t effective) {
    return setresgid(real, effective, UINT32_MAX);
}

int setgroups(size_t count, const uint32_t*) {
    if (count > 65536) return fail(22);
    return count == 0 ? 0 : fail(1);
}

int getgroups(int count, uint32_t*) {
    return count < 0 ? fail(22) : 0;
}

passwd* getpwnam(const char* name) {
    return describe_account<passwd>(find_account(name));
}

passwd* getpwuid(uint32_t id) {
    return describe_account<passwd>(find_account(id));
}

int getpwnam_r(const char* name, passwd* entry, char* buffer, size_t size, passwd** result) {
    return describe(find_account(name), entry, buffer, size, result);
}

int getpwuid_r(uint32_t id, passwd* entry, char* buffer, size_t size, passwd** result) {
    return describe(find_account(id), entry, buffer, size, result);
}

group* getgrnam(const char* name) {
    return describe_account<group>(find_account(name));
}

group* getgrgid(uint32_t id) {
    return describe_account<group>(find_account(id));
}

int getgrnam_r(const char* name, group* entry, char* buffer, size_t size, group** result) {
    return describe(find_account(name), entry, buffer, size, result);
}

int getgrgid_r(uint32_t id, group* entry, char* buffer, size_t size, group** result) {
    return describe(find_account(id), entry, buffer, size, result);
}

int getpgid(int pid) {
    const int self = getpid();
    return pid == 0 || pid == self ? self : fail(pid < 0 ? 22 : 3);
}

int getpgrp() { return getpid(); }

int setpgid(int pid, int group) {
    if (group < 0) return fail(22);
    const int current = getpgid(pid);
    if (current < 0) return -1;
    return group == 0 || group == current ? 0 : fail(1);
}

int kill(int process, int signal) {
    if (signal < 0 || signal > 64) return fail(22);
    const int self = getpid();
    if (process != self && process != 0 && process != -self) return fail(3);
    return signal ? bionic_raise(signal) : 0;
}
