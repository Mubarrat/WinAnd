#include <Windows.h>
#include "libc/grp.h"
#include "libc/pwd.h"
#include "libc/errno.h"
#include "libc/unistd.h"

#include <cstring>
#include <string>
#include <vector>

namespace {
// Iteration mirrors identity.cpp's static account table.
struct AccountRow { const char* name; uint32_t id; };
constexpr AccountRow account_rows[] = {{"root", 0}, {"system", 1000}, {"shell", 2000}, {"u0_a0", 10000}};
thread_local size_t passwd_index = 0;
thread_local size_t group_index = 0;
thread_local char passwd_name[64]{};
thread_local char passwd_passwd[64] = "x";
thread_local char passwd_dir[64] = "/";
thread_local char passwd_shell[96] = "/system/bin/sh";
thread_local char group_name[64]{};
thread_local char group_passwd[64] = "x";
thread_local char* group_members[1] = {nullptr};

passwd* fill_passwd(const AccountRow& row) {
    static thread_local passwd entry;
    std::snprintf(passwd_name, sizeof(passwd_name), "%s", row.name);
    entry.pw_name = passwd_name;
    entry.pw_passwd = passwd_passwd;
    entry.pw_uid = row.id;
    entry.pw_gid = row.id;
    entry.pw_gecos = const_cast<char*>("");
    entry.pw_dir = passwd_dir;
    entry.pw_shell = passwd_shell;
    return &entry;
}
group* fill_group(const AccountRow& row) {
    static thread_local group entry;
    std::snprintf(group_name, sizeof(group_name), "%s", row.name);
    entry.gr_name = group_name;
    entry.gr_passwd = group_passwd;
    entry.gr_gid = row.id;
    entry.gr_mem = group_members;
    return &entry;
}

struct UtmpEntry {
    char name_buf[32]{};
    char line_buf[32]{};
    char host_buf[256]{};
    int32_t pid = 0;
    int32_t type = 7; // USER_PROCESS
    int32_t tv_sec = 0;
    int32_t tv_usec = 0;
    char id_buf[4]{};
    char reserved[68]{};
};
thread_local UtmpEntry utmp_entry;
thread_local std::string utmp_name_value = "guest";
thread_local std::string utmp_file_value = "/var/run/utmp";

} // namespace

extern "C" BIONIC_CALL passwd* bionic_getpwent(void) {
    if (passwd_index >= sizeof(account_rows) / sizeof(account_rows[0])) return nullptr;
    return fill_passwd(account_rows[passwd_index++]);
}
extern "C" BIONIC_CALL void bionic_setpwent(void) { passwd_index = 0; }
extern "C" BIONIC_CALL void bionic_endpwent(void) { passwd_index = 0; }

extern "C" BIONIC_CALL group* bionic_getgrent(void) {
    if (group_index >= sizeof(account_rows) / sizeof(account_rows[0])) return nullptr;
    return fill_group(account_rows[group_index++]);
}
extern "C" BIONIC_CALL void bionic_setgrent(void) { group_index = 0; }
extern "C" BIONIC_CALL void bionic_endgrent(void) { group_index = 0; }

extern "C" BIONIC_CALL int bionic_getgrouplist(const char* user, uint32_t group, uint32_t* groups, int* count) {
    (void)user;
    if (!count) { errno = 14; return -1; }
    if (!groups || *count < 1) { *count = 1; return -1; }
    groups[0] = group;
    *count = 1;
    return 0;
}
extern "C" BIONIC_CALL char* bionic_getlogin(void) {
    static thread_local char buffer[64];
    DWORD size = sizeof(buffer);
    if (GetUserNameA(buffer, &size)) return buffer;
    return const_cast<char*>("guest");
}
extern "C" BIONIC_CALL int bionic_getlogin_r(char* buffer, size_t length) {
    if (!buffer || length == 0) { errno = 14; return 22; }
    const char* name = bionic_getlogin();
    if (std::strlen(name) + 1 > length) return 34;
    std::strcpy(buffer, name);
    return 0;
}

struct BionicUtmp {
    int32_t ut_type;
    int32_t ut_pid;
    char ut_line[32];
    char ut_id[4];
    char ut_user[32];
    char ut_host[256];
    int32_t tv_sec;
    int32_t tv_usec;
    char reserved[64];
};
extern "C" BIONIC_CALL BionicUtmp* bionic_getutent(void) {
    static thread_local bool served = false;
    if (served) return nullptr;
    served = true;
    auto* entry = reinterpret_cast<BionicUtmp*>(&utmp_entry);
    // Layout differs from UtmpEntry; fill through the guest struct instead.
    static thread_local BionicUtmp guest_entry{};
    std::memset(&guest_entry, 0, sizeof(guest_entry));
    guest_entry.ut_type = 7;
    guest_entry.ut_pid = getpid();
    std::snprintf(guest_entry.ut_user, sizeof(guest_entry.ut_user), "%s", utmp_name_value.c_str());
    std::snprintf(guest_entry.ut_line, sizeof(guest_entry.ut_line), "%s", "pts/0");
    return &guest_entry;
}
extern "C" BIONIC_CALL void bionic_setutent(void) {}
extern "C" BIONIC_CALL void bionic_endutent(void) {}
extern "C" BIONIC_CALL int bionic_pututline(const BionicUtmp* entry) {
    (void)entry;
    return 0;
}
extern "C" BIONIC_CALL void bionic_utmpname(const char* file) {
    if (file) utmp_file_value = file;
}
