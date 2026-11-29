#include "libc/resolv.h"

#include <array>
#include <cstring>
#include <limits.h>
#include <new>
#include <string_view>
#include <vector>

#include "libc/errno.h"
#include "libc/sys/random.h"

namespace {

void write_u16(unsigned char* destination, unsigned value) {
    destination[0] = static_cast<unsigned char>(value >> 8);
    destination[1] = static_cast<unsigned char>(value);
}

int encode_domain(const char* domain, std::array<unsigned char, 255>& output,
                  size_t& output_size) {
    if (!domain) {
        errno = 14;
        return -1;
    }

    const size_t length = std::strlen(domain);
    if (!length || (length == 1 && domain[0] == '.')) {
        output[0] = 0;
        output_size = 1;
        return 0;
    }

    size_t start = 0;
    output_size = 0;
    while (start < length) {
        const auto dot = std::string_view(domain + start, length - start).find('.');
        const size_t label_size = dot == std::string_view::npos ? length - start : dot;
        if (!label_size || label_size > 63 || output_size + label_size + 2 > output.size()) {
            errno = 22;
            return -1;
        }
        output[output_size++] = static_cast<unsigned char>(label_size);
        std::memcpy(output.data() + output_size, domain + start, label_size);
        output_size += label_size;
        if (dot == std::string_view::npos) break;
        start += dot + 1;
        if (start == length) break;
    }
    output[output_size++] = 0;
    return 0;
}

} // namespace

extern "C" BIONIC_CALL int bionic_res_mkquery(
    int operation, const char* domain, int rr_class, int rr_type,
    const unsigned char* data, int data_length, const unsigned char*, unsigned char* buffer,
    int buffer_length) {
    if (operation != 0 && operation != 1) {
        errno = 95;
        return -1;
    }
    if (rr_class < 0 || rr_class > 0xffff || rr_type < 0 || rr_type > 0xffff ||
        data_length < 0) {
        errno = 22;
        return -1;
    }
    if (!buffer) {
        errno = 14;
        return -1;
    }
    if (operation == 1 && data_length && !data) {
        errno = 14;
        return -1;
    }

    std::array<unsigned char, 255> encoded_domain{};
    size_t encoded_size = 0;
    if (operation == 0 && encode_domain(domain, encoded_domain, encoded_size) != 0) return -1;
    if (operation == 1) {
        encoded_domain[0] = 0;
        encoded_size = 1;
    }

    constexpr size_t header_size = 12;
    const size_t record_size = operation == 1 ? 10 + static_cast<size_t>(data_length) : 0;
    const size_t packet_size = header_size + encoded_size +
        (operation == 0 ? 4 : record_size);
    if (packet_size > 0xffff || buffer_length < 0 ||
        static_cast<size_t>(buffer_length) < packet_size) {
        errno = 90;
        return -1;
    }

    try {
        std::vector<unsigned char> packet(packet_size);
        uint16_t identifier;
        if (getrandom(&identifier, sizeof(identifier), 0) != sizeof(identifier)) return -1;
        std::memcpy(packet.data(), &identifier, sizeof(identifier));
        packet[2] = static_cast<unsigned char>((operation << 3) | (operation == 0 ? 1 : 0));
        packet[3] = 0;
        write_u16(packet.data() + (operation == 0 ? 4 : 6), 1);
        std::memcpy(packet.data() + header_size, encoded_domain.data(), encoded_size);

        auto* record = packet.data() + header_size + encoded_size;
        if (operation == 0) {
            write_u16(record, static_cast<unsigned>(rr_type));
            write_u16(record + 2, static_cast<unsigned>(rr_class));
        } else {
            write_u16(record, static_cast<unsigned>(rr_type));
            write_u16(record + 2, static_cast<unsigned>(rr_class));
            write_u16(record + 8, static_cast<unsigned>(data_length));
            if (data_length) std::memcpy(record + 10, data, static_cast<size_t>(data_length));
        }
        std::memcpy(buffer, packet.data(), packet_size);
        return static_cast<int>(packet_size);
    } catch (const std::bad_alloc&) {
        errno = 12;
        return -1;
    }
}

int __b64_ntop(const unsigned char* source, size_t size, char* destination, size_t capacity) {
    constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const size_t groups = size / 3 + (size % 3 != 0);
    if (groups > INT_MAX / 4 || !capacity || groups > (capacity - 1) / 4)
        return -1;

    char* output = destination;
    while (size >= 3) {
        *output++ = alphabet[source[0] >> 2];
        *output++ = alphabet[((source[0] & 3) << 4) | (source[1] >> 4)];
        *output++ = alphabet[((source[1] & 15) << 2) | (source[2] >> 6)];
        *output++ = alphabet[source[2] & 63];
        source += 3;
        size -= 3;
    }
    if (size) {
        const unsigned next = size == 2 ? source[1] : 0;
        *output++ = alphabet[source[0] >> 2];
        *output++ = alphabet[((source[0] & 3) << 4) | (next >> 4)];
        *output++ = size == 2 ? alphabet[(next & 15) << 2] : '=';
        *output++ = '=';
    }
    *output = '\0';
    return static_cast<int>(groups * 4);
}
