#include <WinSock2.h>
#include <WS2tcpip.h>
#include <iphlpapi.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define WINAND_BIONIC_NATIVE_INTERFACE_NAMES
#include "libc/arpa/inet.h"
#include "libc/errno.h"
#include "libc/malloc.h"
#include "libc/net/if.h"
#include "libc/netdb.h"
#include "libc/sys/socket.h"

// Implemented directly (not via WinSock) because the guest inet.h macros
// rename htonl/ntohl to these symbols; calling the host names here recursed.
extern "C" BIONIC_CALL uint32_t bionic_htonl(uint32_t value) {
    return (value << 24) | ((value & 0xFF00u) << 8) | ((value >> 8) & 0xFF00u) | (value >> 24);
}
extern "C" BIONIC_CALL uint16_t bionic_htons(uint16_t value) {
    return static_cast<uint16_t>((value << 8) | (value >> 8));
}
extern "C" BIONIC_CALL uint32_t bionic_ntohl(uint32_t value) { return bionic_htonl(value); }
extern "C" BIONIC_CALL uint16_t bionic_ntohs(uint16_t value) { return bionic_htons(value); }

namespace {

uint32_t parse_ipv4_loose(const char* text) {
    // BSD inet_network semantics: a.b.c.d / a.b.c / a.b / a with decimal,
    // octal (leading 0), hex (leading 0x) parts and overflow checks.
    if (!text || !*text) return 0xFFFFFFFFu;
    uint64_t parts[4]{};
    int count = 0;
    const char* cursor = text;
    while (*cursor) {
        if (count >= 4) return 0xFFFFFFFFu;
        char* end = nullptr;
        const unsigned long long value = std::strtoull(cursor, &end, 0);
        if (end == cursor) return 0xFFFFFFFFu;
        if (value > 0xFFFFFFFFull) return 0xFFFFFFFFu;
        parts[count++] = value;
        if (*end == '\0') { cursor = end; break; }
        if (*end != '.') return 0xFFFFFFFFu;
        cursor = end + 1;
        if (!*cursor) return 0xFFFFFFFFu;
    }
    uint32_t result = 0;
    if (count == 1) {
        if (parts[0] > 0xFFFFFFFFull) return 0xFFFFFFFFu;
        result = static_cast<uint32_t>(parts[0]);
    } else if (count == 2) {
        if (parts[0] > 0xFF || parts[1] > 0xFFFFFF) return 0xFFFFFFFFu;
        result = (static_cast<uint32_t>(parts[0]) << 24) | static_cast<uint32_t>(parts[1]);
    } else if (count == 3) {
        if (parts[0] > 0xFF || parts[1] > 0xFF || parts[2] > 0xFFFF) return 0xFFFFFFFFu;
        result = (static_cast<uint32_t>(parts[0]) << 24) | (static_cast<uint32_t>(parts[1]) << 16) |
                 static_cast<uint32_t>(parts[2]);
    } else if (count == 4) {
        for (int i = 0; i < 4; ++i) if (parts[i] > 0xFF) return 0xFFFFFFFFu;
        result = (static_cast<uint32_t>(parts[0]) << 24) | (static_cast<uint32_t>(parts[1]) << 16) |
                 (static_cast<uint32_t>(parts[2]) << 8) | static_cast<uint32_t>(parts[3]);
    }
    return bionic_htonl(result);
}

unsigned char* ether_storage(bool reset) {
    static thread_local unsigned char storage[6]{};
    if (reset) std::memset(storage, 0, sizeof(storage));
    return storage;
}

} // namespace

extern "C" BIONIC_CALL uint32_t bionic_inet_network(const char* text) {
    return parse_ipv4_loose(text);
}

extern "C" BIONIC_CALL struct bionic_in_addr bionic_inet_makeaddr(uint32_t network, uint32_t host) {
    struct bionic_in_addr address{};
    address.s_addr = bionic_htonl((bionic_ntohl(network) & 0xFFFFFF00u) | (bionic_ntohl(host) & 0xFFu));
    // BSD makeaddr packs net in the high bytes and host in the low byte(s)
    // per class; the common a.b.c.d form above matches IN_CLASSA/B/C usage
    // where host supplies the remaining low bytes. Recompute properly:
    const uint32_t net = bionic_ntohl(network);
    uint32_t host_part = bionic_ntohl(host);
    uint32_t combined = 0;
    if ((net & 0x80000000u) == 0) { // class A: 8-bit net, 24-bit host
        combined = (net & 0xFF000000u) | (host_part & 0x00FFFFFFu);
    } else if ((net & 0xC0000000u) == 0x80000000u) { // class B
        combined = (net & 0xFFFF0000u) | (host_part & 0x0000FFFFu);
    } else { // class C and D/E
        combined = (net & 0xFFFFFF00u) | (host_part & 0xFFu);
    }
    address.s_addr = bionic_htonl(combined);
    return address;
}

extern "C" BIONIC_CALL uint32_t bionic_inet_lnaof(struct bionic_in_addr address) {
    const uint32_t host = bionic_ntohl(address.s_addr);
    if ((host & 0x80000000u) == 0) return bionic_htonl(host & 0x00FFFFFFu);
    if ((host & 0xC0000000u) == 0x80000000u) return bionic_htonl(host & 0x0000FFFFu);
    return bionic_htonl(host & 0xFFu);
}

extern "C" BIONIC_CALL uint32_t bionic_inet_netof(struct bionic_in_addr address) {
    const uint32_t host = bionic_ntohl(address.s_addr);
    if ((host & 0x80000000u) == 0) return bionic_htonl(host & 0xFF000000u);
    if ((host & 0xC0000000u) == 0x80000000u) return bionic_htonl(host & 0xFFFF0000u);
    return bionic_htonl(host & 0xFFFFFF00u);
}

extern "C" BIONIC_CALL int bionic_inet_nsap_addr(const char* text, unsigned char* address, int length) {
    (void)length;
    if (!text || !address) return -1;
    // NSAP textual form: dotted hex pairs separated by '.'.
    int count = 0;
    const char* cursor = text;
    if (*cursor == '.') ++cursor;
    while (*cursor) {
        char* end = nullptr;
        const unsigned long value = std::strtoul(cursor, &end, 16);
        if (end == cursor || value > 0xFF) return -1;
        address[count++] = static_cast<unsigned char>(value);
        if (*end == '\0') break;
        if (*end != '.') return -1;
        cursor = end + 1;
        if (!*cursor) return -1;
    }
    return count;
}

extern "C" BIONIC_CALL char* bionic_inet_nsap_ntoa(int length, const unsigned char* address) {
    static thread_local char buffer[256];
    if (!address || length < 0 || length > 20) { errno = 22; return nullptr; }
    std::snprintf(buffer, sizeof(buffer), ".");
    size_t used = 1;
    for (int i = 0; i < length; ++i) {
        const int written = std::snprintf(buffer + used, sizeof(buffer) - used, "%02x.", address[i]);
        if (written < 0) break;
        used += static_cast<size_t>(written);
    }
    return buffer;
}

extern "C" BIONIC_CALL unsigned char* bionic_ether_aton(const char* text) {
    unsigned char* storage = ether_storage(true);
    struct bionic_in_addr unused{};
    (void)unused;
    if (!text) return nullptr;
    unsigned int values[6]{};
    char extra = 0;
    if (std::sscanf(text, "%x:%x:%x:%x:%x:%x%c", &values[0], &values[1], &values[2],
                    &values[3], &values[4], &values[5], &extra) != 6) {
        if (std::sscanf(text, "%x:%x:%x:%x:%x:%x", &values[0], &values[1], &values[2],
                        &values[3], &values[4], &values[5]) != 6) return nullptr;
    }
    for (int i = 0; i < 6; ++i) {
        if (values[i] > 0xFF) return nullptr;
        storage[i] = static_cast<unsigned char>(values[i]);
    }
    return storage;
}

extern "C" BIONIC_CALL unsigned char* bionic_ether_aton_r(const char* text, unsigned char* storage) {
    if (!text || !storage) return nullptr;
    unsigned int values[6]{};
    if (std::sscanf(text, "%x:%x:%x:%x:%x:%x%*c", &values[0], &values[1], &values[2],
                    &values[3], &values[4], &values[5]) != 6) return nullptr;
    for (int i = 0; i < 6; ++i) {
        if (values[i] > 0xFF) return nullptr;
        storage[i] = static_cast<unsigned char>(values[i]);
    }
    return storage;
}

extern "C" BIONIC_CALL char* bionic_ether_ntoa(const unsigned char* address) {
    static thread_local char buffer[18];
    if (!address) return nullptr;
    std::snprintf(buffer, sizeof(buffer), "%02x:%02x:%02x:%02x:%02x:%02x",
                  address[0], address[1], address[2], address[3], address[4], address[5]);
    return buffer;
}

extern "C" BIONIC_CALL char* bionic_ether_ntoa_r(const unsigned char* address, char* buffer) {
    if (!address || !buffer) return nullptr;
    std::snprintf(buffer, 18, "%02x:%02x:%02x:%02x:%02x:%02x",
                  address[0], address[1], address[2], address[3], address[4], address[5]);
    return buffer;
}

extern "C" BIONIC_CALL struct bionic_if_nameindex* bionic_if_nameindex(void) {
    MIB_IF_TABLE2* table = nullptr;
    const DWORD status = GetIfTable2(&table);
    if (status != NO_ERROR || !table) { errno = 5; return nullptr; }
    std::vector<struct bionic_if_nameindex> entries;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const auto& row = table->Table[i];
        struct bionic_if_nameindex entry{};
        entry.if_index = static_cast<unsigned int>(row.InterfaceIndex);
        entry.if_name = static_cast<char*>(bionic_malloc(16));
        if (!entry.if_name) { FreeMibTable(table); errno = 12; return nullptr; }
        const int wanted = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, row.Alias,
                                               static_cast<int>(std::wcslen(row.Alias)), nullptr, 0, nullptr, nullptr);
        const int copied = wanted > 0
            ? WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, row.Alias,
                                  static_cast<int>(std::wcslen(row.Alias)), entry.if_name, 15, nullptr, nullptr)
            : 0;
        if (copied > 0) entry.if_name[copied] = '\0';
        else entry.if_name[0] = '\0';
        entries.push_back(entry);
    }
    FreeMibTable(table);
    using NameIndex = struct bionic_if_nameindex;
    auto* array = static_cast<NameIndex*>(bionic_malloc((entries.size() + 1) * sizeof(NameIndex)));
    if (!array) { errno = 12; return nullptr; }
    for (size_t i = 0; i < entries.size(); ++i) array[i] = entries[i];
    NameIndex terminator{0, nullptr};
    array[entries.size()] = terminator;
    return array;
}

extern "C" BIONIC_CALL void bionic_if_freenameindex(struct bionic_if_nameindex* entries) {
    if (!entries) return;
    for (size_t i = 0; entries[i].if_name; ++i) bionic_free(entries[i].if_name);
    bionic_free(entries);
}
