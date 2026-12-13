#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int __b64_ntop(const unsigned char* source, size_t size, char* destination,
                         size_t capacity);
BIONIC_API int bionic_res_mkquery(int operation, const char* domain, int rr_class, int rr_type,
                                 const unsigned char* data, int data_length,
                                 const unsigned char* new_record, unsigned char* buffer,
                                 int buffer_length);
#ifndef WINAND_BIONIC_NATIVE_INTERFACE_NAMES
#define b64_ntop __b64_ntop
#define res_mkquery bionic_res_mkquery
#endif

BIONIC_API uint16_t bionic_ns_get16(const unsigned char* src);
BIONIC_API uint32_t bionic_ns_get32(const unsigned char* src);
BIONIC_API void bionic_ns_put16(uint16_t value, unsigned char* dst);
BIONIC_API void bionic_ns_put32(uint32_t value, unsigned char* dst);
BIONIC_API int bionic_ns_initparse(const unsigned char* msg, size_t msg_len, void* parse_data);
BIONIC_API int bionic_ns_parserr(void* parse_data, int section, int index, void* rr);
BIONIC_API int bionic_ns_skiprr(const unsigned char* ptr, const unsigned char* eom, int section, int count);
BIONIC_API int bionic_ns_name_ntop(const unsigned char* src, char* dst, size_t dst_len);
BIONIC_API int bionic_ns_name_pton(const char* src, unsigned char* dst, size_t dst_len);
BIONIC_API int bionic_ns_name_unpack(const unsigned char* msg, size_t msg_len, const unsigned char* src, char* dst, size_t dst_len);
BIONIC_API int bionic_ns_name_pack(const unsigned char* src, unsigned char* dst, size_t dst_len, const unsigned char** dn_ptrs, unsigned char** last_dst);
BIONIC_API int bionic_ns_name_skip(const unsigned char** ptr, const unsigned char* eom);
BIONIC_API int bionic_ns_name_compress(const unsigned char* src, unsigned char* dst, size_t dst_len, const unsigned char** dn_ptrs, unsigned char** last_dst);
BIONIC_API int bionic_ns_name_uncompress(const unsigned char* msg, size_t msg_len, const unsigned char* src, char* dst, size_t dst_len);
BIONIC_API int bionic_ns_name_ntol(const unsigned char* src, char* dst, size_t dst_len);
BIONIC_API int bionic_ns_name_rollback(const unsigned char* src, unsigned char** dst, int saved);
BIONIC_API int bionic_ns_msg_getflag(const unsigned char* msg, int flag);
BIONIC_API int bionic_ns_samename(const char* a, const char* b);
BIONIC_API const char* bionic_ns_format_ttl(uint32_t ttl);
BIONIC_API int bionic_ns_makecanon(const unsigned char* src, unsigned char* dst, size_t dst_len);
BIONIC_API int bionic_ns_sprintrr(const unsigned char* msg, size_t msg_len, const char* name, uint16_t rrclass, uint16_t rrtype, uint32_t ttl, const unsigned char* rdata, uint16_t rdlen, char* dst, size_t dst_len);
BIONIC_API int bionic_ns_sprintrrf(const unsigned char* msg, size_t msg_len, const char* name, uint16_t rrclass, uint16_t rrtype, uint32_t ttl, const unsigned char* rdata, uint16_t rdlen, char* dst, size_t dst_len, const char* fmt);
BIONIC_API int bionic_res_init(void);
BIONIC_API int bionic_res_query(const char* name, int rrclass, int rrtype, unsigned char* answer, int answer_len);
BIONIC_API int bionic_res_search(const char* name, int rrclass, int rrtype, unsigned char* answer, int answer_len);
BIONIC_API int bionic_dn_expand(const unsigned char* msg, size_t msg_len, const unsigned char* src, char* dst, size_t dst_len);

#ifdef __cplusplus
}
#endif
