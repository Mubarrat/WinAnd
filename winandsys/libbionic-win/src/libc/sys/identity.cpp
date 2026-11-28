#include "libc/pwd.h"
#include "libc/signal.h"
#include "libc/unistd.h"
#include "libc/errno.h"

#include <cstring>

namespace {

constexpr uint32_t guest_app_id = 10000;
struct Account { const char* name; uint32_t id; };
constexpr Account accounts[] = {{"root", 0}, {"system", 1000}, {"shell", 2000}, {"u0_a0", guest_app_id}};

static_assert(sizeof(passwd) == 48);

passwd* describe(const Account& account) {
    thread_local char name[16];
    thread_local char directory[] = "/";
    thread_local char shell[] = "/system/bin/sh";
    thread_local passwd entry;
    std::strcpy(name, account.name);
    entry = {name, nullptr, account.id, account.id, nullptr, directory, shell};
    return &entry;
}

int fail(int error) {
    errno = error;
    return -1;
}

} // namespace

uint32_t getuid() { return guest_app_id; }
uint32_t geteuid() { return getuid(); }
uint32_t getgid() { return guest_app_id; }
uint32_t getegid() { return getgid(); }

int getgroups(int count, uint32_t*) {
    return count < 0 ? fail(22) : 0;
}

passwd* getpwnam(const char* name) {
    for (const auto& account : accounts)
        if (std::strcmp(name, account.name) == 0) return describe(account);
    return nullptr;
}

passwd* getpwuid(uint32_t id) {
    for (const auto& account : accounts)
        if (id == account.id) return describe(account);
    return nullptr;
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
