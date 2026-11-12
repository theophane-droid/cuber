
#include "util.h"
#include "bcvm.h"
#include <string.h>

const char* bcvm_errstr(int err){
    switch (err){
        case BCERR_OK: return "ok";
        case BCERR_STEP_LIMIT: return "step limit reached";
        case BCERR_STACK_OVER: return "stack overflow";
        case BCERR_STACK_UNDER: return "stack underflow";
        case BCERR_CONST_OOB: return "constant index out of range";
        case BCERR_CODE_OOB: return "instruction pointer out of code";
        case BCERR_TYPE: return "type error";
        case BCERR_DIV_ZERO: return "division by zero";
        case BCERR_HOSTCALL: return "host call failed";
        case BCERR_POLICY_NET: return "policy: network disabled";
        case BCERR_POLICY_PROC: return "policy: process execution disabled";
        case BCERR_POLICY_FS: return "policy: filesystem disabled";
        case BCERR_FS_PATH: return "filesystem path rejected (jail)";
        case BCERR_NET_FAIL: return "network operation failed";
        case BCERR_FS_FAIL: return "filesystem operation failed";
        case BCERR_PROC_FAIL: return "process execution failed";
        case BCERR_REGEX_UNAVAIL: return "regex unavailable";
        case BCERR_UNSUPPORTED: return "unsupported operation";
        case BCERR_OOM: return "out of memory";
        case BCERR_PROC_NOTFOUND: return "procedure not found";
        case BCERR_PROC_BADARGS: return "procedure argument count mismatch";
        case BCERR_PROC_TABLE_FULL: return "procedure table full";
        case BCERR_PROC_STACK_OVER: return "procedure stack overflow";
        case BCERR_PROC_NOFRAME: return "RET/ARG outside a procedure frame";
        case BCERR_PROC_OOB: return "procedure return offset invalid";
        case BCERR_BC_FORMAT: return "invalid bytecode format";
        case BCERR_PROC_IMPORT: return "module import failed";
        case BCERR_CFG_NOTFOUND: return "config entry not found";
        case BCERR_CFG_OVERFLOW: return "config table overflow";
        default: return "unknown error";
    }
}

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
