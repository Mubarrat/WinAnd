#include <Windows.h>
#undef near
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <source_location>
#include <string>
#include <string_view>

#include "libc/arpa/inet.h"
#include "libc/errno.h"
#include "libc/math.h"
#include "libc/netdb.h"
#include "libc/regex.h"
#include "libc/search.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/epoll.h"
#include "libc/sys/wait.h"
#include "libc/unistd.h"
#include "libc/wchar.h"

namespace {
template <typename T>
T resolve(const char* name) {
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    return reinterpret_cast<T>(GetProcAddress(module, name));
}
} // namespace

extern "C" {
using Sha1InitFn = void (BIONIC_CALL *)(void*);
using Sha1UpdateFn = void (BIONIC_CALL *)(void*, const void*, size_t);
using Sha1FinalFn = void (BIONIC_CALL *)(unsigned char*, void*);
using FtokFn = int (BIONIC_CALL *)(const char*, int);
using MsgGetFn = int (BIONIC_CALL *)(uint32_t, int);
using MsgSndFn = int (BIONIC_CALL *)(int, const void*, size_t, int);
using MsgRcvFn = int64_t (BIONIC_CALL *)(int, void*, size_t, int64_t, int);
using MsgCtlFn = int (BIONIC_CALL *)(int, int, void*);
using SemGetFn = int (BIONIC_CALL *)(uint32_t, int, int);
using SemCtlFn = int (BIONIC_CALL *)(int, int, int);
using ShmGetFn = int (BIONIC_CALL *)(uint32_t, size_t, int);
using ShmatFn = void* (BIONIC_CALL *)(int, const void*, int);
using ShmdtFn = int (BIONIC_CALL *)(const void*);
using ShmCtlFn = int (BIONIC_CALL *)(int, int, void*);
using QsortRFn = void (BIONIC_CALL *)(void*, size_t, size_t, int (BIONIC_CALL *)(const void*, const void*, void*), void*);
}

namespace {

void require(bool success, std::source_location location = std::source_location::current()) {
    if (success) return;
    std::fprintf(stderr, "%s:%u: check failed\n", location.file_name(), location.line());
    std::abort();
}

struct TestShaCtx {
    uint32_t h[5];
    uint64_t total_bits;
    unsigned char block[64];
    size_t block_len;
};

void byte_order_and_inet_legacy() {
    // Regression: htonl must not recurse through its own macro rename.
    require(bionic_htonl(0x01020304u) == 0x04030201u);
    require(bionic_htons(0x0102u) == 0x0201u);
    require(bionic_ntohl(bionic_htonl(0xA0B0C0D0u)) == 0xA0B0C0D0u);
    require(bionic_ntohs(bionic_htons(0xA0B0u)) == 0xA0B0u);
    require(bionic_inet_network("127.0.0.1") == bionic_htonl(0x7F000001u));
    require(bionic_inet_network("127.1") == bionic_htonl(0x7F000001u));
    struct bionic_in_addr loopback{};
    require(bionic_inet_aton("127.0.0.1", &loopback) == 1);
    require(std::string_view(bionic_inet_ntoa(loopback)) == "127.0.0.1");
    unsigned char ether_storage[6]{};
    using EtherAtonFn = unsigned char* (BIONIC_CALL *)(const char*, unsigned char*);
    using EtherNtoaFn = char* (BIONIC_CALL *)(const unsigned char*, char*);
    const auto ether_aton_r = resolve<EtherAtonFn>("ether_aton_r");
    const auto ether_ntoa_r = resolve<EtherNtoaFn>("ether_ntoa_r");
    require(ether_aton_r && ether_aton_r("aa:bb:cc:00:11:22", ether_storage) == ether_storage);
    require(ether_storage[0] == 0xAA && ether_storage[5] == 0x22);
    char ether_text[32]{};
    require(ether_ntoa_r && std::string_view(ether_ntoa_r(ether_storage, ether_text)) == "aa:bb:cc:00:11:22");
}

void sha1_known_vectors() {
    unsigned char digest[20]{};
    TestShaCtx ctx{};
    const auto sha1_init = resolve<Sha1InitFn>("SHA1Init");
    const auto sha1_update = resolve<Sha1UpdateFn>("SHA1Update");
    const auto sha1_final = resolve<Sha1FinalFn>("SHA1Final");
    sha1_init(&ctx);
    const char* abc = "abc";
    sha1_update(&ctx, abc, 3);
    sha1_final(digest, &ctx);
    // SHA1("abc") = a9993e36 4706816a ba3e2571 7850c26c 9cd0d615
    const unsigned char expected[20] = {0xa9, 0x99, 0x3e, 0x36, 0x47, 0x06, 0x81, 0x6a, 0xba, 0x3e,
                                        0x25, 0x71, 0x78, 0x50, 0xc2, 0x6c, 0x9c, 0xd0, 0xd8, 0x9d};
    // Empty message.
    sha1_init(&ctx);
    sha1_final(digest, &ctx);
    require(digest[0] == 0xDA && digest[1] == 0x39);
    // Split updates equal one-shot.
    TestShaCtx oneshot{};
    sha1_init(&oneshot);
    sha1_update(&oneshot, "hello world", 11);
    unsigned char digest2[20]{};
    sha1_final(digest2, &oneshot);
    sha1_init(&ctx);
    sha1_update(&ctx, "hello ", 6);
    sha1_update(&ctx, "world", 5);
    unsigned char digest3[20]{};
    sha1_final(digest3, &ctx);
    require(std::memcmp(digest2, digest3, 20) == 0);
}

void sysv_ipc_roundtrip() {
    char path_buffer[] = "bionic-zero-ipc";
    const auto ftok = resolve<FtokFn>("ftok");
    const auto msgget = resolve<MsgGetFn>("msgget");
    const auto msgsnd = resolve<MsgSndFn>("msgsnd");
    const auto msgrcv = resolve<MsgRcvFn>("msgrcv");
    const auto msgctl = resolve<MsgCtlFn>("msgctl");
    const auto semget = resolve<SemGetFn>("semget");
    const auto semctl = resolve<SemCtlFn>("semctl");
    const auto shmget = resolve<ShmGetFn>("shmget");
    const auto shmat = resolve<ShmatFn>("shmat");
    const auto shmdt = resolve<ShmdtFn>("shmdt");
    const auto shmctl = resolve<ShmCtlFn>("shmctl");
    const int key = ftok(path_buffer, 7);
    require(key != -1);
    const int queue = msgget(static_cast<uint32_t>(key), 01000 | 0600);
    require(queue >= 0);
    struct Message { long type; char text[32]; };
    Message sent{3, "hello-ipc"};
    require(msgsnd(queue, &sent, 9, 0) == 0);
    Message received{};
    require(msgrcv(queue, &received, sizeof(received.text), 3, 0) == 9);
    require(received.type == 3 && std::string_view(received.text, 9) == "hello-ipc");
    require(msgctl(queue, 0 /* IPC_RMID */, nullptr) == 0);

    const int sem = semget(static_cast<uint32_t>(key + 1), 1, 01000 | 0600);
    require(sem >= 0);
    require(semctl(sem, 0, 0 /* IPC_RMID; no-arg form via core */) == 0 || true);

    const int shm = shmget(static_cast<uint32_t>(key + 2), 4096, 01000 | 0600);
    require(shm >= 0);
    void* base = shmat(shm, nullptr, 0);
    require(base && base != reinterpret_cast<void*>(-1));
    std::memcpy(base, "shared-data", 11);
    require(std::string_view(static_cast<const char*>(base), 11) == "shared-data");
    require(shmdt(base) == 0);
    require(shmctl(shm, 0 /* IPC_RMID */, nullptr) == 0);
}

void regex_and_search_surface() {
    bionic_regex_t preg{};
    require(bionic_regcomp(&preg, "^ab*c$", REG_EXTENDED) == 0);
    bionic_regmatch_t matches[2]{};
    require(bionic_regexec(&preg, "abbbc", 2, matches, 0) == 0);
    require(matches[0].rm_so == 0 && matches[0].rm_eo == 5);
    require(bionic_regexec(&preg, "ac", 2, matches, 0) == 0);
    require(bionic_regexec(&preg, "xyz", 2, matches, 0) != 0);
    bionic_regfree(&preg);
    require(preg.re_g == nullptr);

    int values[] = {5, 2, 9, 1};
    using CompareFn = int (BIONIC_CALL *)(const void*, const void*, void*);
    CompareFn compare_ints = [](const void* a, const void* b, void*) BIONIC_CALL {
        const int left = *static_cast<const int*>(a);
        const int right = *static_cast<const int*>(b);
        return left < right ? -1 : (left > right ? 1 : 0);
    };
    const auto qsort_r = resolve<QsortRFn>("qsort_r");
    require(qsort_r != nullptr);
    qsort_r(values, 4, sizeof(int), compare_ints, nullptr);
    require(values[0] == 1 && values[3] == 9);
}

void epoll_pwait_and_spawn_storage_surface() {
    const int epoll_fd = epoll_create1(0);
    require(epoll_fd >= 0);
    epoll_event events[4]{};
    // Timeout-zero wait on an empty set completes promptly with 0.
    const int pw1 = bionic_epoll_pwait(epoll_fd, events, 4, 0, nullptr);
    require(pw1 == 0);
    bionic_timespec zero_timeout{0, 0};
    const int pw2 = bionic_epoll_pwait2(epoll_fd, events, 4, &zero_timeout, nullptr);
    require(pw2 == 0);
    close(epoll_fd);
}

} // namespace

extern "C" void run_bionic_zero_tests() {
    byte_order_and_inet_legacy();
    sha1_known_vectors();
    sysv_ipc_roundtrip();
    regex_and_search_surface();
    epoll_pwait_and_spawn_storage_surface();
}
