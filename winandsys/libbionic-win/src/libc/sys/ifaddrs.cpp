#include <winsock2.h>
#include <Windows.h>
#include <ipifcons.h>
#include <iphlpapi.h>
#include <iptypes.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <vector>

#include "libc/ifaddrs.h"
#include "libc/malloc.h"
#define WINAND_BIONIC_NATIVE_INTERFACE_NAMES
#include "libc/net/if.h"
#undef WINAND_BIONIC_NATIVE_INTERFACE_NAMES
#include "libc/errno.h"

namespace {

constexpr unsigned if_up = 0x1;
constexpr unsigned if_broadcast = 0x2;
constexpr unsigned if_loopback = 0x8;
constexpr unsigned if_running = 0x40;
constexpr unsigned if_multicast = 0x1000;

void set_prefix_mask(unsigned char* mask, unsigned prefix, unsigned maximum) {
    for (unsigned bit = 0; bit < maximum; ++bit)
        mask[bit / 8] = static_cast<unsigned char>(
            mask[bit / 8] | (bit < prefix ? 0x80U >> (bit % 8) : 0));
}

void* append_address(bionic_ifaddrs** tail, const char* name, unsigned flags,
                     const sockaddr* source, unsigned prefix) {
    if (!source || (source->sa_family != AF_INET && source->sa_family != AF_INET6)) return nullptr;
    const bool ipv4 = source->sa_family == AF_INET;
    const size_t name_size = std::strlen(name) + 1;
    const size_t address_offset = (sizeof(bionic_ifaddrs) + name_size + alignof(sockaddr_storage) - 1) &
        ~(alignof(sockaddr_storage) - 1);
    const size_t storage_size = sizeof(sockaddr_storage);
    const size_t total_size = address_offset + storage_size * (ipv4 && (flags & if_broadcast) ? 3 : 2);
    auto* memory = static_cast<unsigned char*>(bionic_malloc(total_size));
    if (!memory) return nullptr;
    std::memset(memory, 0, total_size);

    auto* item = reinterpret_cast<bionic_ifaddrs*>(memory);
    auto* name_copy = reinterpret_cast<char*>(memory + sizeof(*item));
    std::memcpy(name_copy, name, name_size);
    auto* address = reinterpret_cast<sockaddr_storage*>(memory + address_offset);
    auto* netmask = address + 1;
    auto* broadcast = ipv4 && (flags & if_broadcast) ? netmask + 1 : nullptr;

    const size_t address_size = ipv4 ? sizeof(sockaddr_in) : sizeof(sockaddr_in6);
    std::memcpy(address, source, address_size);
    address->ss_family = ipv4 ? BIONIC_AF_INET : BIONIC_AF_INET6;
    netmask->ss_family = address->ss_family;
    if (ipv4) {
        auto* mask = reinterpret_cast<sockaddr_in*>(netmask);
        mask->sin_port = 0;
        mask->sin_addr.s_addr = 0;
        set_prefix_mask(reinterpret_cast<unsigned char*>(&mask->sin_addr), prefix, 32);
        if (broadcast) {
            *reinterpret_cast<sockaddr_in*>(broadcast) = *reinterpret_cast<sockaddr_in*>(address);
            auto* broadcast_address = reinterpret_cast<sockaddr_in*>(broadcast);
            broadcast_address->sin_family = BIONIC_AF_INET;
            broadcast_address->sin_port = 0;
            broadcast_address->sin_addr.s_addr |= ~mask->sin_addr.s_addr;
        }
    } else {
        auto* mask = reinterpret_cast<sockaddr_in6*>(netmask);
        mask->sin6_port = 0;
        mask->sin6_flowinfo = 0;
        mask->sin6_scope_id = 0;
        set_prefix_mask(reinterpret_cast<unsigned char*>(&mask->sin6_addr), prefix, 128);
    }
    item->ifa_name = name_copy;
    item->ifa_flags = flags;
    item->ifa_addr = reinterpret_cast<bionic_sockaddr*>(address);
    item->ifa_netmask = reinterpret_cast<bionic_sockaddr*>(netmask);
    item->ifa_broadaddr = reinterpret_cast<bionic_sockaddr*>(broadcast);
    *tail = item;
    return item;
}

unsigned interface_flags(const IP_ADAPTER_ADDRESSES* adapter, bool ipv4) {
    unsigned flags = 0;
    if (adapter->OperStatus == IfOperStatusUp) flags |= if_up | if_running;
    if (adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) flags |= if_loopback;
    else if (ipv4) flags |= if_broadcast;
    if (!(adapter->Flags & IP_ADAPTER_NO_MULTICAST)) flags |= if_multicast;
    return flags;
}

int windows_error(DWORD error) {
    switch (error) {
    case ERROR_NOT_ENOUGH_MEMORY: return 12;
    case ERROR_ACCESS_DENIED: return 13;
    case ERROR_INVALID_PARAMETER: return 22;
    case ERROR_NO_DATA: return 0;
    default: return 5;
    }
}

} // namespace

int bionic_getifaddrs(bionic_ifaddrs** result) {
    if (!result) {
        errno = 14;
        return -1;
    }
    *result = nullptr;

    ULONG capacity = 0;
    ULONG status = GetAdaptersAddresses(AF_UNSPEC,
        GAA_FLAG_INCLUDE_PREFIX | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
        GAA_FLAG_SKIP_DNS_SERVER, nullptr, nullptr, &capacity);
    if (status == ERROR_NO_DATA) return 0;
    if (status != ERROR_BUFFER_OVERFLOW) {
        errno = windows_error(status);
        return -1;
    }

    try {
        std::vector<unsigned char> storage(capacity);
        auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
        status = GetAdaptersAddresses(AF_UNSPEC,
            GAA_FLAG_INCLUDE_PREFIX | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
            GAA_FLAG_SKIP_DNS_SERVER, nullptr, adapters, &capacity);
        if (status == ERROR_NO_DATA) return 0;
        if (status != NO_ERROR) {
            errno = windows_error(status);
            return -1;
        }

        bionic_ifaddrs** tail = result;
        for (auto* adapter = adapters; adapter; adapter = adapter->Next) {
            for (auto* address = adapter->FirstUnicastAddress; address; address = address->Next) {
                if (!address->Address.lpSockaddr) continue;
                const bool ipv4 = address->Address.lpSockaddr->sa_family == AF_INET;
                const unsigned index = ipv4 ? adapter->IfIndex : adapter->Ipv6IfIndex;
                char name[BIONIC_IF_NAMESIZE]{};
                if (!bionic_if_indextoname(index, name)) {
                    if (errno == 19) continue;
                    bionic_freeifaddrs(*result);
                    *result = nullptr;
                    return -1;
                }
                const auto flags = interface_flags(adapter, ipv4);
                if (!append_address(tail, name, flags, address->Address.lpSockaddr,
                                    address->OnLinkPrefixLength)) {
                    bionic_freeifaddrs(*result);
                    *result = nullptr;
                    if (!errno) errno = 12;
                    return -1;
                }
                tail = &(*tail)->ifa_next;
            }
        }
        return 0;
    } catch (const std::bad_alloc&) {
        bionic_freeifaddrs(*result);
        *result = nullptr;
        errno = 12;
        return -1;
    }
}

void bionic_freeifaddrs(bionic_ifaddrs* addresses) {
    while (addresses) {
        auto* next = addresses->ifa_next;
        bionic_free(addresses);
        addresses = next;
    }
}
