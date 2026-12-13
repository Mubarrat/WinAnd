#pragma once
#include <stdint.h>
static inline uint16_t bswap_16(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }
static inline uint32_t bswap_32(uint32_t v) { return ((v & 0xffu) << 24) | ((v & 0xff00u) << 8) | ((v >> 8) & 0xff00u) | ((v >> 24) & 0xffu); }
static inline uint64_t bswap_64(uint64_t v) { return ((uint64_t)bswap_32((uint32_t)v) << 32) | bswap_32((uint32_t)(v >> 32)); }
#define bswap16(v) bswap_16((uint16_t)(v))
#define bswap32(v) bswap_32((uint32_t)(v))
#define bswap64(v) bswap_64((uint64_t)(v))
