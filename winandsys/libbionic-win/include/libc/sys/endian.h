#pragma once
/* WinAnd endian: little-endian identity + byte-swap helpers. */
#include <stdint.h>
static inline uint32_t winand_bswap32_(uint32_t v) { return ((v & 0xffu) << 24) | ((v & 0xff00u) << 8) | ((v >> 8) & 0xff00u) | ((v >> 24) & 0xffu); }
static inline uint64_t winand_bswap64_(uint64_t v) { return ((uint64_t)winand_bswap32_((uint32_t)v) << 32) | winand_bswap32_((uint32_t)(v >> 32)); }
static inline uint16_t winand_bswap16_(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }
#define htobe16(x) winand_bswap16_((uint16_t)(x))
#define htole16(x) (x)
#define be16toh(x) winand_bswap16_((uint16_t)(x))
#define le16toh(x) (x)
#define htobe32(x) winand_bswap32_((uint32_t)(x))
#define htole32(x) (x)
#define be32toh(x) winand_bswap32_((uint32_t)(x))
#define le32toh(x) (x)
#define htobe64(x) winand_bswap64_((uint64_t)(x))
#define htole64(x) (x)
#define be64toh(x) winand_bswap64_((uint64_t)(x))
#define le64toh(x) (x)
