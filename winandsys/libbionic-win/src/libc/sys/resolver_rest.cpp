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
#include "libc/netdb.h"
#include "libc/resolv.h"
#include "libc/sys/socket.h"

#pragma comment(lib, "ws2_32.lib")

namespace {

uint16_t get_u16(const unsigned char* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
uint32_t get_u32(const unsigned char* p) {
    return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3];
}
void put_u16(unsigned char* p, uint16_t v) { p[0] = static_cast<unsigned char>(v >> 8); p[1] = static_cast<unsigned char>(v); }
void put_u32(unsigned char* p, uint32_t v) {
    p[0] = static_cast<unsigned char>(v >> 24); p[1] = static_cast<unsigned char>(v >> 16);
    p[2] = static_cast<unsigned char>(v >> 8); p[3] = static_cast<unsigned char>(v);
}

// Expand a possibly-compressed domain name at `src` in message `msg`.
int expand_name(const unsigned char* msg, size_t msg_len, const unsigned char* src,
                char* dst, size_t dst_len, int* consumed) {
    size_t used = 0;
    bool jumped = false;
    const unsigned char* cursor = src;
    int hops = 0;
    while (cursor < msg + msg_len) {
        const unsigned char label = *cursor;
        if (label == 0) {
            if (!jumped && consumed) *consumed = static_cast<int>(cursor - src + 1);
            if (used) { if (used >= dst_len) return -1; dst[used++] = '\0'; }
            else { if (dst_len == 0) return -1; dst[0] = '\0'; used = 1; }
            return static_cast<int>(used);
        }
        if ((label & 0xC0) == 0xC0) {
            if (cursor + 1 >= msg + msg_len) return -1;
            const size_t offset = ((label & 0x3F) << 8) | cursor[1];
            if (offset >= msg_len || ++hops > 16) return -1;
            if (!jumped) { if (consumed) *consumed = static_cast<int>(cursor - src + 2); jumped = true; }
            cursor = msg + offset;
            continue;
        }
        if (label > 63) return -1;
        if (cursor + 1 + label > msg + msg_len) return -1;
        if (used + label + (used ? 1 : 0) >= dst_len) return -1;
        if (used) dst[used++] = '.';
        std::memcpy(dst + used, cursor + 1, label);
        used += label;
        cursor += 1 + label;
    }
    return -1;
}

int skip_name(const unsigned char* msg, size_t msg_len, const unsigned char* src) {
    int consumed = 0;
    char scratch[256];
    if (expand_name(msg, msg_len, src, scratch, sizeof(scratch), &consumed) < 0) return -1;
    return consumed;
}

int encode_name(const char* name, unsigned char* out, size_t out_len) {
    if (!name || !out) return -1;
    size_t used = 0;
    const char* cursor = name;
    while (*cursor) {
        const char* dot = std::strchr(cursor, '.');
        const size_t label = dot ? static_cast<size_t>(dot - cursor) : std::strlen(cursor);
        if (label == 0) break;
        if (label > 63 || used + label + 1 >= out_len) return -1;
        out[used++] = static_cast<unsigned char>(label);
        std::memcpy(out + used, cursor, label);
        used += label;
        cursor += label;
        if (*cursor == '.') ++cursor;
    }
    if (used + 1 > out_len) return -1;
    out[used++] = 0;
    return static_cast<int>(used);
}

} // namespace

extern "C" BIONIC_CALL uint16_t bionic_ns_get16(const unsigned char* src) { return get_u16(src); }
extern "C" BIONIC_CALL uint32_t bionic_ns_get32(const unsigned char* src) { return get_u32(src); }
extern "C" BIONIC_CALL void bionic_ns_put16(uint16_t value, unsigned char* dst) { put_u16(dst, value); }
extern "C" BIONIC_CALL void bionic_ns_put32(uint32_t value, unsigned char* dst) { put_u32(dst, value); }

extern "C" BIONIC_CALL int bionic_ns_initparse(const unsigned char* msg, size_t msg_len, void* parse_data) {
    struct NsMsg { const unsigned char* msg; size_t len; int counts[5]; const unsigned char* sections[5]; };
    auto* parsed = static_cast<NsMsg*>(parse_data);
    if (!msg || msg_len < 12 || !parsed) { errno = 22; return -1; }
    parsed->msg = msg;
    parsed->len = msg_len;
    parsed->counts[0] = get_u16(msg + 4);
    parsed->counts[1] = get_u16(msg + 6);
    parsed->counts[2] = get_u16(msg + 8);
    parsed->counts[3] = get_u16(msg + 10);
    parsed->counts[4] = 0;
    const unsigned char* cursor = msg + 12;
    for (int q = 0; q < parsed->counts[0]; ++q) {
        const int skipped = skip_name(msg, msg_len, cursor);
        if (skipped < 0 || cursor + skipped + 4 > msg + msg_len) return -1;
        cursor += skipped + 4;
    }
    for (int section = 1; section < 4; ++section) {
        parsed->sections[section] = cursor;
        for (int i = 0; i < parsed->counts[section]; ++i) {
            const int skipped = skip_name(msg, msg_len, cursor);
            if (skipped < 0) return -1;
            cursor += skipped;
            if (cursor + 10 > msg + msg_len) return -1;
            const uint16_t rdlen = get_u16(cursor + 8);
            cursor += 10 + rdlen;
            if (cursor > msg + msg_len) return -1;
        }
    }
    parsed->sections[0] = msg + 12;
    parsed->sections[4] = cursor;
    return 0;
}

extern "C" BIONIC_CALL int bionic_ns_parserr(void* parse_data, int section, int index, void* rr) {
    struct NsMsg { const unsigned char* msg; size_t len; int counts[5]; const unsigned char* sections[5]; };
    struct NsRecord { char name[256]; uint16_t type, rrclass; uint32_t ttl; uint16_t rdlen; const unsigned char* rdata; };
    auto* parsed = static_cast<NsMsg*>(parse_data);
    auto* record = static_cast<NsRecord*>(rr);
    if (!parsed || !record || section < 0 || section > 3 || index < 0 || index >= parsed->counts[section]) {
        errno = 22;
        return -1;
    }
    const unsigned char* cursor = parsed->sections[section];
    if (section == 0) {
        for (int i = 0; i < index; ++i) {
            const int skipped = skip_name(parsed->msg, parsed->len, cursor);
            if (skipped < 0) return -1;
            cursor += skipped + 4;
        }
    } else {
        for (int i = 0; i < index; ++i) {
            const int skipped = skip_name(parsed->msg, parsed->len, cursor);
            if (skipped < 0) return -1;
            cursor += skipped;
            const uint16_t rdlen = get_u16(cursor + 8);
            cursor += 10 + rdlen;
        }
    }
    int consumed = 0;
    if (expand_name(parsed->msg, parsed->len, cursor, record->name, sizeof(record->name), &consumed) < 0) return -1;
    cursor += consumed;
    record->type = get_u16(cursor);
    record->rrclass = get_u16(cursor + 2);
    if (section == 0) {
        record->ttl = 0;
        record->rdlen = 0;
        record->rdata = nullptr;
    } else {
        record->ttl = get_u32(cursor + 4);
        record->rdlen = get_u16(cursor + 8);
        record->rdata = cursor + 10;
    }
    return 0;
}

extern "C" BIONIC_CALL int bionic_ns_skiprr(const unsigned char* ptr, const unsigned char* eom, int section, int count) {
    const unsigned char* cursor = ptr;
    for (int i = 0; i < count; ++i) {
        const int skipped = skip_name(ptr, static_cast<size_t>(eom - ptr), cursor);
        if (skipped < 0) return -1;
        cursor += skipped;
        if (section == 0) {
            cursor += 4;
        } else {
            if (cursor + 10 > eom) return -1;
            cursor += 10 + get_u16(cursor + 8);
        }
        if (cursor > eom) return -1;
    }
    return static_cast<int>(cursor - ptr);
}

extern "C" BIONIC_CALL int bionic_ns_name_ntop(const unsigned char* src, char* dst, size_t dst_len) {
    // AOSP ns_name_ntop takes an uncompressed wire name. Expand dots form.
    char expanded[256];
    int consumed = 0;
    // Treat src as a standalone message for expansion purposes.
    const int written = expand_name(src, 255 + 12, src, expanded, sizeof(expanded), &consumed);
    (void)consumed;
    if (written < 0) return -1;
    std::snprintf(dst, dst_len, "%s", expanded);
    return 0;
}

extern "C" BIONIC_CALL int bionic_ns_name_pton(const char* src, unsigned char* dst, size_t dst_len) {
    return encode_name(src, dst, dst_len);
}

extern "C" BIONIC_CALL int bionic_ns_name_unpack(const unsigned char* msg, size_t msg_len,
                                                  const unsigned char* src, char* dst, size_t dst_len) {
    int consumed = 0;
    return expand_name(msg, msg_len, src, dst, dst_len, &consumed);
}

extern "C" BIONIC_CALL int bionic_ns_name_pack(const unsigned char* src, unsigned char* dst, size_t dst_len,
                                                const unsigned char** dn_ptrs, unsigned char** last_dst) {
    (void)dn_ptrs; (void)last_dst;
    if (!src || !dst) return -1;
    const size_t length = std::strlen(reinterpret_cast<const char*>(src));
    // src may already be wire format when first byte is a label length < 64
    // and the string contains no dots at label boundaries; DNS callers pass
    // dotted text here. Encode dotted text.
    const int written = encode_name(reinterpret_cast<const char*>(src), dst, dst_len);
    if (written < 0) return -1;
    (void)length;
    return written;
}

extern "C" BIONIC_CALL int bionic_ns_name_skip(const unsigned char** ptr, const unsigned char* eom) {
    if (!ptr || !*ptr || !eom) return -1;
    char scratch[256];
    int consumed = 0;
    // msg base unknown; use ptr window as message bound (compressed pointers
    // into earlier message bytes still resolve when eom is message end and
    // src offset base is the message start stored by callers in practice
    // via the leading byte trick; fall back to label walk).
    const unsigned char* cursor = *ptr;
    int hops = 0;
    while (cursor < eom) {
        const unsigned char label = *cursor;
        if (label == 0) { *ptr = cursor + 1; return 0; }
        if ((label & 0xC0) == 0xC0) {
            if (cursor + 1 >= eom) return -1;
            *ptr = cursor + 2;
            return 0;
        }
        if (label > 63 || cursor + 1 + label >= eom) return -1;
        cursor += 1 + label;
        if (++hops > 128) return -1;
    }
    return -1;
}

extern "C" BIONIC_CALL int bionic_ns_name_compress(const unsigned char* src, unsigned char* dst, size_t dst_len,
                                                   const unsigned char** dn_ptrs, unsigned char** last_dst) {
    int written = encode_name(reinterpret_cast<const char*>(src), dst, dst_len);
    // encode_name expects dotted text; compression table is ignored (output
    // is valid uncompressed wire format).
    (void)dn_ptrs; (void)last_dst;
    return written;
}

extern "C" BIONIC_CALL int bionic_ns_name_uncompress(const unsigned char* msg, size_t msg_len,
                                                     const unsigned char* src, char* dst, size_t dst_len) {
    return bionic_ns_name_unpack(msg, msg_len, src, dst, dst_len);
}

extern "C" BIONIC_CALL int bionic_ns_name_ntol(const unsigned char* src, char* dst, size_t dst_len) {
    return bionic_ns_name_ntop(src, dst, dst_len);
}

extern "C" BIONIC_CALL int bionic_ns_name_rollback(const unsigned char* src, unsigned char** dst, int saved) {
    (void)src;
    if (dst && saved >= 0) *dst -= saved;
    return 0;
}

extern "C" BIONIC_CALL int bionic_ns_msg_getflag(const unsigned char* msg, int flag) {
    if (!msg) return 0;
    const uint16_t flags_word = get_u16(msg + 2);
    switch (flag) {
    case 0: return (flags_word >> 15) & 1; // QR
    case 1: return (flags_word >> 11) & 0xF; // opcode
    case 2: return (flags_word >> 10) & 1; // AA
    case 3: return (flags_word >> 9) & 1; // TC
    case 4: return (flags_word >> 8) & 1; // RD
    case 5: return (flags_word >> 7) & 1; // RA
    case 6: return flags_word & 0xF; // rcode
    default: return 0;
    }
}

extern "C" BIONIC_CALL int bionic_ns_samename(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (std::tolower(static_cast<unsigned char>(*a)) != std::tolower(static_cast<unsigned char>(*b)))
            return 0;
        ++a; ++b;
    }
    return *a == *b;
}

extern "C" BIONIC_CALL const char* bionic_ns_format_ttl(uint32_t ttl) {
    static thread_local char buffer[32];
    uint32_t remaining = ttl;
    const uint32_t weeks = remaining / 604800; remaining %= 604800;
    const uint32_t days = remaining / 86400; remaining %= 86400;
    const uint32_t hours = remaining / 3600; remaining %= 3600;
    const uint32_t minutes = remaining / 60; remaining %= 60;
    std::string out;
    auto append = [&](uint32_t value, const char* suffix) {
        if (value) { out += std::to_string(value); out += suffix; out += ' '; }
    };
    append(weeks, "w"); append(days, "d"); append(hours, "h"); append(minutes, "m");
    if (remaining || out.empty()) { out += std::to_string(remaining); out += 's'; }
    else out.pop_back();
    std::snprintf(buffer, sizeof(buffer), "%s", out.c_str());
    return buffer;
}

extern "C" BIONIC_CALL int bionic_ns_makecanon(const unsigned char* src, unsigned char* dst, size_t dst_len) {
    if (!src || !dst) return -1;
    size_t used = 0;
    const unsigned char* cursor = src;
    while (*cursor) {
        const unsigned char label = *cursor;
        if (label > 63 || used + label + 1 >= dst_len) return -1;
        dst[used++] = label;
        for (int i = 0; i < label; ++i)
            dst[used++] = static_cast<unsigned char>(std::tolower(cursor[1 + i]));
        cursor += 1 + label;
    }
    if (used + 1 > dst_len) return -1;
    dst[used++] = 0;
    return static_cast<int>(used);
}

extern "C" BIONIC_CALL int bionic_ns_sprintrr(const unsigned char* msg, size_t msg_len, const char* name,
                                                uint16_t rrclass, uint16_t rrtype, uint32_t ttl,
                                                const unsigned char* rdata, uint16_t rdlen,
                                                char* dst, size_t dst_len) {
    (void)msg; (void)msg_len;
    if (!dst) return -1;
    if (rrtype == 1 && rdlen == 4) { // A
        const int written = std::snprintf(dst, dst_len, "%s %u %s %u %u.%u.%u.%u", name, ttl,
                                          "IN", rrtype, rdata[0], rdata[1], rdata[2], rdata[3]);
        return written < 0 ? -1 : 0;
    }
    const int written = std::snprintf(dst, dst_len, "%s %u CLASS%u TYPE%u %u bytes", name, ttl, rrclass, rrtype, rdlen);
    return written < 0 ? -1 : 0;
}

extern "C" BIONIC_CALL int bionic_ns_sprintrrf(const unsigned char* msg, size_t msg_len, const char* name,
                                                uint16_t rrclass, uint16_t rrtype, uint32_t ttl,
                                                const unsigned char* rdata, uint16_t rdlen,
                                                char* dst, size_t dst_len, const char* fmt) {
    (void)fmt;
    return bionic_ns_sprintrr(msg, msg_len, name, rrclass, rrtype, ttl, rdata, rdlen, dst, dst_len);
}
