
#include "util.h"
#include <string.h>

bool rd_u8(const uint8_t** p, const uint8_t* end, uint8_t* out){
    if (*p + 1 > end) return false;
    *out = **p; (*p)++;
    return true;
}
bool rd_u16(const uint8_t** p, const uint8_t* end, uint16_t* out){
    if (*p + 2 > end) return false;
    *out = (uint16_t)((*p)[0] | ((*p)[1] << 8)); (*p)+=2; return true;
}
bool rd_u32(const uint8_t** p, const uint8_t* end, uint32_t* out){
    if (*p + 4 > end) return false;
    *out = (uint32_t)((*p)[0] | ((*p)[1] << 8) | ((*p)[2] << 16) | ((*p)[3] << 24)); (*p)+=4; return true;
}
bool rd_s32(const uint8_t** p, const uint8_t* end, int32_t* out){
    if (!rd_u32(p, end, (uint32_t*)out)) return false;
    return true;
}
bool rd_i64(const uint8_t** p, const uint8_t* end, int64_t* out){
    if (*p + 8 > end) return false;
    uint64_t v = 0;
    for (int i=0;i<8;i++){ v |= ((uint64_t)(*p)[i]) << (8*i); }
    *out = (int64_t)v; (*p)+=8; return true;
}
bool rd_f64(const uint8_t** p, const uint8_t* end, double* out){
    if (*p + 8 > end) return false;
    uint64_t v = 0;
    for (int i=0;i<8;i++){ v |= ((uint64_t)(*p)[i]) << (8*i); }
    double d;
    memcpy(&d, &v, sizeof(double));
    *out = d; (*p)+=8; return true;
}
bool rd_bytes(const uint8_t** p, const uint8_t* end, uint8_t* dst, size_t n){
    if (*p + n > end) return false;
    memcpy(dst, *p, n);
    *p += n;
    return true;
}
