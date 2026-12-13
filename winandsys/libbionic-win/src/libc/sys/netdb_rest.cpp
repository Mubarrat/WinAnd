#include <WinSock2.h>
#include <WS2tcpip.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "libc/errno.h"
#include "libc/malloc.h"
#include "libc/netdb.h"
#include "libc/sys/socket.h"

#pragma comment(lib, "ws2_32.lib")

namespace {

thread_local struct bionic_hostent host_entry;
thread_local char host_name_storage[256];
thread_local char host_addr_storage[16];
thread_local char* host_addr_list[2] = {host_addr_storage, nullptr};
thread_local char* host_aliases[1] = {nullptr};

thread_local struct bionic_protoent proto_entry;
thread_local char proto_name_storage[64];
thread_local char* proto_aliases[1] = {nullptr};

struct StaticService { const char* name; const char* proto; int port; const char* aliases[2]; };
constexpr StaticService services[] = {
    {"echo", "tcp", 7, {nullptr, nullptr}}, {"echo", "udp", 7, {nullptr, nullptr}},
    {"discard", "tcp", 9, {"sink", nullptr}}, {"discard", "udp", 9, {"sink", nullptr}},
    {"daytime", "tcp", 13, {nullptr, nullptr}}, {"daytime", "udp", 13, {nullptr, nullptr}},
    {"chargen", "tcp", 19, {"ttytst", nullptr}}, {"chargen", "udp", 19, {"ttytst", nullptr}},
    {"ftp-data", "tcp", 20, {nullptr, nullptr}}, {"ftp", "tcp", 21, {nullptr, nullptr}},
    {"ssh", "tcp", 22, {nullptr, nullptr}}, {"telnet", "tcp", 23, {nullptr, nullptr}},
    {"smtp", "tcp", 25, {"mail", nullptr}}, {"domain", "tcp", 53, {"dns", nullptr}},
    {"domain", "udp", 53, {"dns", nullptr}}, {"http", "tcp", 80, {"www", "www-http"}},
    {"pop2", "tcp", 109, {nullptr, nullptr}}, {"pop3", "tcp", 110, {nullptr, nullptr}},
    {"imap", "tcp", 143, {"imap2", nullptr}}, {"https", "tcp", 443, {nullptr, nullptr}},
    {"mysql", "tcp", 3306, {nullptr, nullptr}}, {"postgres", "tcp", 5432, {nullptr, nullptr}},
};

struct StaticProto { const char* name; int number; const char* aliases[2]; };
constexpr StaticProto protocols[] = {
    {"hopopt", 0, {nullptr, nullptr}}, {"icmp", 1, {nullptr, nullptr}},
    {"igmp", 2, {nullptr, nullptr}}, {"ggp", 3, {nullptr, nullptr}},
    {"ip", 4, {nullptr, nullptr}}, {"tcp", 6, {nullptr, nullptr}},
    {"pup", 12, {nullptr, nullptr}}, {"udp", 17, {nullptr, nullptr}},
    {"idp", 22, {nullptr, nullptr}}, {"ipv6", 41, {nullptr, nullptr}},
    {"ipv6-route", 43, {nullptr, nullptr}}, {"ipv6-frag", 44, {nullptr, nullptr}},
    {"esp", 50, {nullptr, nullptr}}, {"ah", 51, {nullptr, nullptr}},
    {"icmpv6", 58, {nullptr, nullptr}}, {"ipv6-nonxt", 59, {nullptr, nullptr}},
    {"ospf", 89, {nullptr, nullptr}}, {"sctp", 132, {nullptr, nullptr}},
};

struct StaticNet { const char* name; uint32_t net; const char* aliases[2]; };
constexpr StaticNet networks[] = {
    {"loopback", 0x7F000000u, {"localhost", nullptr}},
};

struct ServentStorage {
    char name[64]{};
    char* aliases[3]{nullptr, nullptr, nullptr};
    char proto[8]{};
    int port = 0;
};
thread_local ServentStorage servent_storage;

struct ProtoentStorage {
    char name[64]{};
    char* aliases[3]{nullptr, nullptr, nullptr};
    int number = 0;
};
thread_local ProtoentStorage proto_storage;

struct NetentStorage {
    char name[64]{};
    char* aliases[3]{nullptr, nullptr, nullptr};
    int type = 0;
    uint32_t net = 0;
};
thread_local NetentStorage net_storage;
thread_local size_t net_index = 0;
thread_local size_t servent_index = 0;
thread_local size_t proto_index = 0;

char* dup_string(const char* text) {
    if (!text) return nullptr;
    const size_t length = std::strlen(text) + 1;
    auto* copy = static_cast<char*>(bionic_malloc(length));
    if (copy) std::memcpy(copy, text, length);
    return copy;
}

struct bionic_hostent* copy_hostent(const char* canonical, const unsigned char* address, int address_type, int length) {
    std::snprintf(host_name_storage, sizeof(host_name_storage), "%s", canonical ? canonical : "");
    std::memset(host_addr_storage, 0, sizeof(host_addr_storage));
    if (address && length > 0) std::memcpy(host_addr_storage, address, static_cast<size_t>(length < 16 ? length : 16));
    host_entry.h_name = host_name_storage;
    host_entry.h_aliases = host_aliases;
    host_entry.h_addrtype = address_type;
    host_entry.h_length = length;
    host_entry.h_addr_list = host_addr_list;
    return &host_entry;
}

} // namespace

extern "C" BIONIC_CALL struct bionic_hostent* bionic_gethostbyname2(const char* name, int family) {
    if (!name) { h_errno = 1; return nullptr; }
    in_addr ipv4{};
    if (family == AF_INET || family == AF_UNSPEC) {
        if (InetPtonA(AF_INET, name, &ipv4) == 1)
            return copy_hostent(name, reinterpret_cast<const unsigned char*>(&ipv4), AF_INET, 4);
    }
    if (family == AF_INET6 || family == AF_UNSPEC) {
        in6_addr ipv6{};
        if (InetPtonA(AF_INET6, name, &ipv6) == 1)
            return copy_hostent(name, ipv6.u.Byte, AF_INET6, 16);
    }
    addrinfo hints{};
    hints.ai_family = family == AF_UNSPEC ? AF_UNSPEC : family;
    addrinfo* result = nullptr;
    if (getaddrinfo(name, nullptr, &hints, &result) != 0 || !result) { h_errno = 1; return nullptr; }
    struct bionic_hostent* entry = nullptr;
    if (result->ai_addr && result->ai_family == AF_INET) {
        const auto* sin = reinterpret_cast<const sockaddr_in*>(result->ai_addr);
        entry = copy_hostent(result->ai_canonname ? result->ai_canonname : name,
                             reinterpret_cast<const unsigned char*>(&sin->sin_addr), AF_INET, 4);
    } else if (result->ai_addr && result->ai_family == AF_INET6) {
        const auto* sin6 = reinterpret_cast<const sockaddr_in6*>(result->ai_addr);
        entry = copy_hostent(result->ai_canonname ? result->ai_canonname : name,
                             sin6->sin6_addr.u.Byte, AF_INET6, 16);
    } else {
        h_errno = 4;
    }
    freeaddrinfo(result);
    h_errno = entry ? 0 : 1;
    return entry;
}

// bionic_gethostbyname is defined in socket.cpp; _r/fornet forwarders use it.

extern "C" BIONIC_CALL struct bionic_hostent* bionic_gethostbyaddr(const void* address, int length, int family) {
    if (!address || length <= 0) { h_errno = 1; return nullptr; }
    char text[64]{};
    const char* printed = family == AF_INET6
        ? InetNtopA(AF_INET6, address, text, sizeof(text))
        : InetNtopA(AF_INET, address, text, sizeof(text));
    if (!printed) { h_errno = 1; return nullptr; }
    addrinfo hints{};
    hints.ai_flags = AI_CANONNAME;
    addrinfo* result = nullptr;
    if (getaddrinfo(text, nullptr, &hints, &result) != 0 || !result) {
        // Reverse lookup failed: still return the numeric host honestly.
        return copy_hostent(text, static_cast<const unsigned char*>(address), family, length);
    }
    struct bionic_hostent* entry = copy_hostent(
        result->ai_canonname ? result->ai_canonname : text,
        static_cast<const unsigned char*>(address), family, length);
    freeaddrinfo(result);
    h_errno = 0;
    return entry;
}

extern "C" BIONIC_CALL int bionic_gethostbyname_r(const char* name, struct bionic_hostent* entry,
                                                  char* buffer, size_t length, struct bionic_hostent** result, int* h_errnop) {
    (void)buffer; (void)length;
    *result = bionic_gethostbyname(name);
    if (h_errnop) *h_errnop = h_errno;
    if (!*result) return h_errno ? h_errno : 1;
    *entry = **result;
    return 0;
}
extern "C" BIONIC_CALL int bionic_gethostbyname2_r(const char* name, int family, struct bionic_hostent* entry,
                                                   char* buffer, size_t length, struct bionic_hostent** result, int* h_errnop) {
    (void)buffer; (void)length;
    *result = bionic_gethostbyname2(name, family);
    if (h_errnop) *h_errnop = h_errno;
    if (!*result) return h_errno ? h_errno : 1;
    *entry = **result;
    return 0;
}
extern "C" BIONIC_CALL int bionic_gethostbyaddr_r(const void* address, int length, int family,
                                                  struct bionic_hostent* entry, char* buffer, size_t blength,
                                                  struct bionic_hostent** result, int* h_errnop) {
    (void)buffer; (void)blength;
    *result = bionic_gethostbyaddr(address, length, family);
    if (h_errnop) *h_errnop = h_errno;
    if (!*result) return h_errno ? h_errno : 1;
    *entry = **result;
    return 0;
}

thread_local int host_error_code = 0;
extern "C" BIONIC_CALL int* __h_errno_location(void) { return &host_error_code; }

extern "C" BIONIC_CALL struct bionic_hostent* bionic_gethostent(void) {
    // Iterate loopback + this host's own name as the minimal honest set.
    static thread_local int step = 0;
    if (step == 0) {
        step = 1;
        in_addr loopback{};
        loopback.s_addr = htonl(INADDR_LOOPBACK);
        return copy_hostent("localhost", reinterpret_cast<const unsigned char*>(&loopback), AF_INET, 4);
    }
    char name[256]{};
    DWORD size = sizeof(name);
    if (GetComputerNameExA(ComputerNameDnsHostname, name, &size)) {
        step = 2;
        return bionic_gethostbyname(name);
    }
    return nullptr;
}
extern "C" BIONIC_CALL void bionic_sethostent(int stayopen) { (void)stayopen; }
extern "C" BIONIC_CALL void bionic_endhostent(void) {}

extern "C" BIONIC_CALL struct bionic_servent* bionic_getservbyname(const char* name, const char* proto) {
    if (!name) return nullptr;
    for (const auto& service : services) {
        if (std::strcmp(service.name, name) != 0) {
            bool alias_match = false;
            for (const char* alias : service.aliases) if (alias && std::strcmp(alias, name) == 0) alias_match = true;
            if (!alias_match) continue;
        }
        if (proto && std::strcmp(service.proto, proto) != 0) continue;
        std::snprintf(servent_storage.name, sizeof(servent_storage.name), "%s", service.name);
        std::snprintf(servent_storage.proto, sizeof(servent_storage.proto), "%s", service.proto);
        servent_storage.port = htons(static_cast<u_short>(service.port));
        servent_storage.aliases[0] = service.aliases[0] ? const_cast<char*>(service.aliases[0]) : nullptr;
        servent_storage.aliases[1] = service.aliases[1] ? const_cast<char*>(service.aliases[1]) : nullptr;
        servent_storage.aliases[2] = nullptr;
        static thread_local struct bionic_servent entry;
        entry.s_name = servent_storage.name;
        entry.s_aliases = servent_storage.aliases;
        entry.s_port = servent_storage.port;
        entry.s_proto = servent_storage.proto;
        return &entry;
    }
    return nullptr;
}
extern "C" BIONIC_CALL struct bionic_servent* bionic_getservbyport(int port, const char* proto) {
    const int host_port = ntohs(static_cast<u_short>(port));
    for (const auto& service : services) {
        if (service.port != host_port) continue;
        if (proto && std::strcmp(service.proto, proto) != 0) continue;
        return bionic_getservbyname(service.name, service.proto);
    }
    return nullptr;
}
extern "C" BIONIC_CALL struct bionic_servent* bionic_getservent(void) {
    if (servent_index >= sizeof(services) / sizeof(services[0])) return nullptr;
    const auto& service = services[servent_index++];
    return bionic_getservbyname(service.name, service.proto);
}
extern "C" BIONIC_CALL void bionic_setservent(int stayopen) { (void)stayopen; servent_index = 0; }
extern "C" BIONIC_CALL void bionic_endservent(void) { servent_index = 0; }

extern "C" BIONIC_CALL struct bionic_protoent* bionic_getprotobynumber(int number) {
    for (const auto& proto : protocols) {
        if (proto.number != number) continue;
        std::snprintf(proto_storage.name, sizeof(proto_storage.name), "%s", proto.name);
        proto_storage.number = number;
        proto_storage.aliases[0] = proto.aliases[0] ? const_cast<char*>(proto.aliases[0]) : nullptr;
        proto_storage.aliases[1] = proto.aliases[1] ? const_cast<char*>(proto.aliases[1]) : nullptr;
        proto_storage.aliases[2] = nullptr;
        proto_entry.p_name = proto_storage.name;
        proto_entry.p_aliases = proto_storage.aliases;
        proto_entry.p_proto = number;
        return &proto_entry;
    }
    return nullptr;
}
extern "C" BIONIC_CALL struct bionic_protoent* bionic_getprotoent(void) {
    if (proto_index >= sizeof(protocols) / sizeof(protocols[0])) return nullptr;
    return bionic_getprotobynumber(protocols[proto_index++].number);
}
extern "C" BIONIC_CALL void bionic_setprotoent(int stayopen) { (void)stayopen; proto_index = 0; }
extern "C" BIONIC_CALL void bionic_endprotoent(void) { proto_index = 0; }

extern "C" BIONIC_CALL struct bionic_netent* bionic_getnetbyname(const char* name);
extern "C" BIONIC_CALL struct bionic_netent* bionic_getnetbyaddr(uint32_t net, int type) {
    (void)type;
    for (const auto& entry : networks) {
        if (entry.net != net) continue;
        std::snprintf(net_storage.name, sizeof(net_storage.name), "%s", entry.name);
        net_storage.net = static_cast<int>(net);
        net_storage.type = 0;
        net_storage.aliases[0] = entry.aliases[0] ? const_cast<char*>(entry.aliases[0]) : nullptr;
        net_storage.aliases[1] = nullptr;
        net_storage.aliases[2] = nullptr;
        static thread_local struct bionic_netent result;
        result.n_name = net_storage.name;
        result.n_aliases = net_storage.aliases;
        result.n_addrtype = 0;
        result.n_net = net_storage.net;
        return &result;
    }
    return nullptr;
}
extern "C" BIONIC_CALL struct bionic_netent* bionic_getnetbyname(const char* name) {
    if (!name) return nullptr;
    for (const auto& entry : networks) {
        if (std::strcmp(entry.name, name) == 0) return bionic_getnetbyaddr(entry.net, 0);
        for (const char* alias : entry.aliases) if (alias && std::strcmp(alias, name) == 0) return bionic_getnetbyaddr(entry.net, 0);
    }
    return nullptr;
}
extern "C" BIONIC_CALL struct bionic_netent* bionic_getnetent(void) {
    if (net_index >= sizeof(networks) / sizeof(networks[0])) return nullptr;
    return bionic_getnetbyaddr(networks[net_index++].net, 0);
}
extern "C" BIONIC_CALL void bionic_setnetent(int stayopen) { (void)stayopen; net_index = 0; }
extern "C" BIONIC_CALL void bionic_endnetent(void) { net_index = 0; }

extern "C" BIONIC_CALL void bionic_herror(const char* message) {
    std::fprintf(stderr, "%s: %s\n", message ? message : "host lookup error", hstrerror(h_errno));
}
extern "C" BIONIC_CALL const char* bionic_hstrerror(int error) {
    switch (error) {
    case 0: return "Success";
    case 1: return "Unknown host";
    case 2: return "Host name lookup failure";
    case 3: return "Unknown server error";
    case 4: return "No address associated with name";
    default: return "Unknown error";
    }
}

// android_*fornet forwarders (single-network guest: netid/mark ignored).
extern "C" BIONIC_CALL int bionic_android_getaddrinfofornetcontext(const char* node, const char* service,
    const struct bionic_addrinfo* hints, unsigned netid, unsigned mark, void* context,
    struct bionic_addrinfo** result) {
    (void)netid; (void)mark; (void)context;
    return bionic_getaddrinfo(node, service, hints, result);
}
extern "C" BIONIC_CALL struct bionic_hostent* bionic_android_gethostbynamefornet(const char* name, unsigned netid) {
    (void)netid;
    return bionic_gethostbyname(name);
}
extern "C" BIONIC_CALL struct bionic_hostent* bionic_android_gethostbynamefornetcontext(const char* name, unsigned netid, void* context) {
    (void)netid; (void)context;
    return bionic_gethostbyname(name);
}
extern "C" BIONIC_CALL struct bionic_hostent* bionic_android_gethostbyaddrfornet(const void* address, int length, int family, unsigned netid) {
    (void)netid;
    return bionic_gethostbyaddr(address, length, family);
}
extern "C" BIONIC_CALL struct bionic_hostent* bionic_android_gethostbyaddrfornetcontext(const void* address, int length, int family, unsigned netid, void* context) {
    (void)netid; (void)context;
    return bionic_gethostbyaddr(address, length, family);
}
