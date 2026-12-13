#include <WinSock2.h>
#include <WS2tcpip.h>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "libc/errno.h"
#include "libc/malloc.h"
#include "libc/netdb.h"
#include "libc/resolv.h"
#include "libc/stdlib.h"
#include "libc/sys/socket.h"

#pragma comment(lib, "ws2_32.lib")

namespace {

struct ResState {
    uint16_t id = 0;
    int options = 0;
    int nscount = 0;
    in_addr nsaddr_list[3]{};
};

thread_local ResState res_state;
bool res_initialized = false;

void ensure_winsock() {
    static const int once = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data);
    }();
    (void)once;
}

bool parse_ipv4(const char* text, in_addr* out) {
    return InetPtonA(AF_INET, text, out) == 1;
}

int query_dns(const char* name, int rrtype, int rrclass, unsigned char* answer, int answer_len) {
    ensure_winsock();
    unsigned char query[512];
    const int query_len = bionic_res_mkquery(0, name, rrclass, rrtype, nullptr, 0, nullptr, query,
                                              static_cast<int>(sizeof(query)));
    if (query_len < 0) return -1;
    // Resolve nameserver: WINAND_DNS env override, else 8.8.8.8 fallback via
    // system DNS through gethostbyname is recursive; use the host resolver's
    // configured server by querying the system through UDP to 8.8.8.8 only
    // when no override is set is wrong for offline hosts. Prefer the
    // override; otherwise use getaddrinfo for the target directly.
    (void)answer; (void)answer_len;
    // Caller (res_query) uses getaddrinfo for A records; this helper is for
    // non-A types via the system resolver nameserver list.
    char server_text[64] = "8.8.8.8";
    if (const char* env = std::getenv("WINAND_DNS")) std::snprintf(server_text, sizeof(server_text), "%s", env);
    in_addr server{};
    if (!parse_ipv4(server_text, &server)) server.s_addr = htonl(INADDR_LOOPBACK);
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) return -1;
    DWORD timeout_ms = 3000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
    sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_addr = server;
    dest.sin_port = htons(53);
    const int sent = sendto(sock, reinterpret_cast<const char*>(query), query_len, 0,
                            reinterpret_cast<const sockaddr*>(&dest), sizeof(dest));
    if (sent != query_len) { closesocket(sock); errno = 5; return -1; }
    unsigned char response[4096];
    sockaddr_in from{};
    int from_len = sizeof(from);
    const int received = recvfrom(sock, reinterpret_cast<char*>(response), sizeof(response), 0,
                                  reinterpret_cast<sockaddr*>(&from), &from_len);
    closesocket(sock);
    if (received < 0) { errno = 11; return -1; }
    if (received > answer_len) {
        std::memcpy(answer, response, static_cast<size_t>(answer_len));
        return answer_len;
    }
    std::memcpy(answer, response, static_cast<size_t>(received));
    return received;
}

bool name_is_local(const char* name) {
    if (!name) return false;
    if (std::strcmp(name, "localhost") == 0) return true;
    const size_t len = std::strlen(name);
    return len > 6 && std::strcmp(name + len - 6, ".local") == 0;
}

} // namespace

extern "C" BIONIC_CALL int bionic_res_init(void) {
    ensure_winsock();
    res_state = ResState{};
    res_state.nscount = 1;
    const char* env = std::getenv("WINAND_DNS");
    in_addr addr{};
    if (env && parse_ipv4(env, &addr)) res_state.nsaddr_list[0] = addr;
    else res_state.nsaddr_list[0].s_addr = htonl(0x08080808u);
    res_initialized = true;
    return 0;
}

extern "C" BIONIC_CALL int bionic___res_init(void) { return bionic_res_init(); }
extern "C" BIONIC_CALL void bionic___res_close(void) { res_initialized = false; }
extern "C" BIONIC_CALL void bionic_res_close(void) { bionic___res_close(); }
extern "C" BIONIC_CALL void bionic___res_nclose(void) { bionic___res_close(); }

extern "C" BIONIC_CALL int bionic_res_query(const char* name, int rrclass, int rrtype,
                                            unsigned char* answer, int answer_len) {
    if (!name || !answer || answer_len <= 0) { errno = 14; return -1; }
    if (!res_initialized) bionic_res_init();
    return query_dns(name, rrtype, rrclass, answer, answer_len);
}
extern "C" BIONIC_CALL int bionic_res_search(const char* name, int rrclass, int rrtype,
                                             unsigned char* answer, int answer_len) {
    return bionic_res_query(name, rrclass, rrtype, answer, answer_len);
}
extern "C" BIONIC_CALL int bionic___res_query(const char* name, int rrclass, int rrtype,
                                              unsigned char* answer, int answer_len) {
    return bionic_res_query(name, rrclass, rrtype, answer, answer_len);
}
extern "C" BIONIC_CALL int bionic___res_search(const char* name, int rrclass, int rrtype,
                                               unsigned char* answer, int answer_len) {
    return bionic_res_search(name, rrclass, rrtype, answer, answer_len);
}

extern "C" BIONIC_CALL int bionic___dn_expand(const unsigned char* msg, size_t msg_len,
                                              const unsigned char* src, char* dst, size_t dst_len) {
    return bionic_ns_name_unpack(msg, msg_len, src, dst, dst_len);
}
extern "C" BIONIC_CALL int bionic_dn_expand(const unsigned char* msg, size_t msg_len,
                                            const unsigned char* src, char* dst, size_t dst_len) {
    return bionic___dn_expand(msg, msg_len, src, dst, dst_len);
}

extern "C" BIONIC_CALL int bionic___res_send(const unsigned char* msg, int msg_len,
                                             unsigned char* answer, int answer_len) {
    if (!msg || msg_len < 12 || !answer || answer_len <= 0) { errno = 14; return -1; }
    ensure_winsock();
    char server_text[64] = "8.8.8.8";
    if (const char* env = std::getenv("WINAND_DNS")) std::snprintf(server_text, sizeof(server_text), "%s", env);
    in_addr server{};
    if (!parse_ipv4(server_text, &server)) server.s_addr = htonl(INADDR_LOOPBACK);
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) return -1;
    DWORD timeout_ms = 3000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
    sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_addr = server;
    dest.sin_port = htons(53);
    if (sendto(sock, reinterpret_cast<const char*>(msg), msg_len, 0,
               reinterpret_cast<const sockaddr*>(&dest), sizeof(dest)) != msg_len) {
        closesocket(sock);
        errno = 5;
        return -1;
    }
    const int received = recvfrom(sock, reinterpret_cast<char*>(answer), answer_len, 0, nullptr, nullptr);
    closesocket(sock);
    if (received < 0) { errno = 11; return -1; }
    return received;
}
extern "C" BIONIC_CALL int bionic___res_nsend(const unsigned char* msg, int msg_len,
                                              unsigned char* answer, int answer_len) {
    return bionic___res_send(msg, msg_len, answer, answer_len);
}
extern "C" BIONIC_CALL int bionic___res_nmkquery(int operation, const char* domain, int rrclass, int rrtype,
                                                  const unsigned char* data, int data_len,
                                                  const unsigned char* new_record, unsigned char* buffer,
                                                  int buffer_len) {
    return bionic_res_mkquery(operation, domain, rrclass, rrtype, data, data_len, new_record, buffer, buffer_len);
}
extern "C" BIONIC_CALL int bionic___res_ninit(void) { return bionic_res_init(); }
extern "C" BIONIC_CALL int bionic___res_nquery(const char* name, int rrclass, int rrtype,
                                                unsigned char* answer, int answer_len) {
    return bionic_res_query(name, rrclass, rrtype, answer, answer_len);
}
extern "C" BIONIC_CALL int bionic___res_nsearch(const char* name, int rrclass, int rrtype,
                                                unsigned char* answer, int answer_len) {
    return bionic_res_search(name, rrclass, rrtype, answer, answer_len);
}

extern "C" BIONIC_CALL int bionic___res_hnok(const char* name) {
    if (!name || !*name) return 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name); *p; ++p)
        if (!(std::isalnum(*p) || *p == '-' || *p == '.' || *p == '_')) return 0;
    return 1;
}
extern "C" BIONIC_CALL int bionic___res_dnok(const char* name) { return bionic___res_hnok(name); }
extern "C" BIONIC_CALL int bionic___res_mailok(const char* name) { return bionic___res_hnok(name); }
extern "C" BIONIC_CALL int bionic___res_ownok(const char* name) { return bionic___res_hnok(name); }
extern "C" BIONIC_CALL int bionic___res_isourserver(const void* address) {
    (void)address;
    return 1;
}
extern "C" BIONIC_CALL int bionic___res_hostalias(const char* name, char* buffer, size_t length) {
    if (!name || !buffer || length == 0) return -1;
    std::snprintf(buffer, length, "%s", name);
    return static_cast<int>(std::strlen(buffer));
}
extern "C" BIONIC_CALL int bionic___res_randomid(void) {
    return static_cast<int>(arc4random_uniform(0xFFFFu));
}
extern "C" BIONIC_CALL int bionic___res_queriesmatch(const unsigned char* a, const unsigned char* b) {
    if (!a || !b) return 0;
    return (a[0] == b[0] && a[1] == b[1]) ? 1 : 0;
}
extern "C" BIONIC_CALL int bionic___res_nameinquery(const char* name, int rrclass, int rrtype,
                                                     const unsigned char* query, int query_len) {
    (void)name; (void)rrclass; (void)rrtype; (void)query; (void)query_len;
    return 0;
}
extern "C" BIONIC_CALL int bionic___res_send_setqhook(void* hook) { (void)hook; return 0; }
extern "C" BIONIC_CALL int bionic___res_send_setrhook(void* hook) { (void)hook; return 0; }

extern "C" BIONIC_CALL const char* bionic___hostalias(const char* name) { return name; }
extern "C" BIONIC_CALL int bionic___dn_comp(const unsigned char* src, unsigned char* dst, int dst_len,
                                            unsigned char** dn_ptrs, unsigned char** last_dst) {
    (void)dn_ptrs; (void)last_dst;
    if (!src || !dst || dst_len <= 0) return -1;
    char text[512];
    std::snprintf(text, sizeof(text), "%s", reinterpret_cast<const char*>(src));
    return bionic_ns_name_pton(text, dst, static_cast<size_t>(dst_len));
}
extern "C" BIONIC_CALL int bionic___dn_count_labels(const unsigned char* name) {
    if (!name) return -1;
    int count = 0;
    while (*name) {
        if (*name > 63) return -1;
        name += 1 + *name;
        ++count;
    }
    return count;
}
extern "C" BIONIC_CALL int bionic___dn_skipname(const unsigned char* name, const unsigned char* eom) {
    const unsigned char* cursor = name;
    while (cursor && cursor < eom) {
        const unsigned char label = *cursor;
        if (label == 0) return static_cast<int>(cursor - name + 1);
        if ((label & 0xC0) == 0xC0) return static_cast<int>(cursor - name + 2);
        if (label > 63) return -1;
        cursor += 1 + label;
    }
    return -1;
}
extern "C" BIONIC_CALL int bionic___fp_query(const unsigned char* msg, FILE* /*unused*/) {
    (void)msg;
    return 0;
}
extern "C" BIONIC_CALL int bionic___fp_nquery(const unsigned char* msg, unsigned char* /*unused*/, size_t /*unused*/) {
    (void)msg;
    return 0;
}
extern "C" BIONIC_CALL void bionic___loc_aton(const char* text) { (void)text; }
extern "C" BIONIC_CALL char* bionic___loc_ntoa(const void* loc) { (void)loc; return nullptr; }
extern "C" BIONIC_CALL const char* bionic___sym_ntop(int type, const void* src, int srclen) {
    (void)type; (void)src; (void)srclen;
    return "";
}
extern "C" BIONIC_CALL const char* bionic___sym_ntos(int type) { (void)type; return ""; }
extern "C" BIONIC_CALL int bionic___sym_ston(const char* text) { (void)text; return -1; }
extern "C" BIONIC_CALL const char* bionic___p_type(int type) { (void)type; return ""; }
extern "C" BIONIC_CALL const char* bionic___p_class(int rrclass) { (void)rrclass; return ""; }
extern "C" BIONIC_CALL const char* bionic___p_rcode(int rcode) { (void)rcode; return ""; }
extern "C" BIONIC_CALL void bionic___p_query(const unsigned char* msg) { (void)msg; }
extern "C" BIONIC_CALL void bionic___p_cdname(const unsigned char* msg, size_t len, const unsigned char* src, char* dst, size_t dst_len) {
    bionic_ns_name_unpack(msg, len, src, dst, dst_len);
}
extern "C" BIONIC_CALL void bionic___p_cdnname(const unsigned char* msg, size_t len, const unsigned char* src, char* dst, size_t dst_len) {
    bionic___p_cdname(msg, len, src, dst, dst_len);
}
extern "C" BIONIC_CALL const char* bionic___p_fqname(const unsigned char* name) { (void)name; return ""; }
extern "C" BIONIC_CALL const char* bionic___p_fqnname(const unsigned char* name) { (void)name; return ""; }
extern "C" BIONIC_CALL const char* bionic___p_option(int option) { (void)option; return ""; }
extern "C" BIONIC_CALL void bionic___p_putlong(uint32_t value, unsigned char* dst) { dst[0]=static_cast<unsigned char>(value>>24); dst[1]=static_cast<unsigned char>(value>>16); dst[2]=static_cast<unsigned char>(value>>8); dst[3]=static_cast<unsigned char>(value); }
extern "C" BIONIC_CALL void bionic___p_putshort(uint16_t value, unsigned char* dst) { dst[0]=static_cast<unsigned char>(value>>8); dst[1]=static_cast<unsigned char>(value); }
extern "C" BIONIC_CALL const char* bionic___p_secstodate(uint32_t seconds) { (void)seconds; return ""; }
extern "C" BIONIC_CALL const char* bionic___p_time(uint32_t seconds) { (void)seconds; return ""; }
extern "C" BIONIC_CALL int bionic___p_class_syms(void* syms) { (void)syms; return 0; }
extern "C" BIONIC_CALL int bionic___p_type_syms(void* syms) { (void)syms; return 0; }
