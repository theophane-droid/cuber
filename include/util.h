
#ifndef UTIL_H
#define UTIL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* Safe reading helpers (little-endian) */
bool rd_u8(const uint8_t** p, const uint8_t* end, uint8_t* out);
bool rd_u16(const uint8_t** p, const uint8_t* end, uint16_t* out);
bool rd_u32(const uint8_t** p, const uint8_t* end, uint32_t* out);
bool rd_s32(const uint8_t** p, const uint8_t* end, int32_t* out);
bool rd_i64(const uint8_t** p, const uint8_t* end, int64_t* out);
bool rd_f64(const uint8_t** p, const uint8_t* end, double* out);
bool rd_bytes(const uint8_t** p, const uint8_t* end, uint8_t* dst, size_t n);

#endif
