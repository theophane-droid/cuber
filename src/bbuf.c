/* bbuf.c - growable byte buffer shared by the hostcall layer (see bbuf.h) */

#include "bbuf.h"
#include <stdlib.h>
#include <string.h>

/* noinline: under LTO the optimizer re-inlines these bodies into every
   call site, re-duplicating them and growing the Release binary (same
   lesson as the MEM helpers in host_mem.c). */
#if defined(__GNUC__) || defined(__clang__)
#define BB_NOINLINE __attribute__((noinline))
#else
#define BB_NOINLINE
#endif

static void bb_terminate(BBuf* b) {
    if (b->data) b->data[b->len] = 0;
}

int BB_NOINLINE bbuf_reserve(BBuf* b, size_t extra) {
    if (!b) return -1;
    size_t need = b->len + extra + 1;
    if (b->cap >= need) return 0;
    size_t ncap = b->cap ? b->cap : 64;
    while (ncap < need) ncap = (ncap * 3) / 2 + 16;
    uint8_t* nd = (uint8_t*)realloc(b->data, ncap);
    if (!nd) return -1;   /* old contents stay valid and owned by the caller */
    b->data = nd;
    b->cap = ncap;
    bb_terminate(b);
    return 0;
}

int BB_NOINLINE bbuf_append(BBuf* b, const void* p, size_t n) {
    if (!b || (!p && n)) return -1;
    if (n && bbuf_reserve(b, n) != 0) return -1;
    if (n) memcpy(b->data + b->len, p, n);
    b->len += n;
    bb_terminate(b);
    return 0;
}

int bbuf_append_ch(BBuf* b, uint8_t c) {
    return bbuf_append(b, &c, 1);
}

int bbuf_append_cstr(BBuf* b, const char* s) {
    return bbuf_append(b, s, s ? strlen(s) : 0);
}

int bbuf_append_hex(BBuf* b, const uint8_t* d, size_t n) {
    static const char H[] = "0123456789abcdef";
    if (!b || (!d && n)) return -1;
    if (bbuf_reserve(b, n * 2) != 0) return -1;
    for (size_t i = 0; i < n; i++) {
        b->data[b->len++] = H[(d[i] >> 4) & 0xF];
        b->data[b->len++] = H[d[i] & 0xF];
    }
    bb_terminate(b);
    return 0;
}

int bbuf_append_u16le(BBuf* b, uint16_t w) {
    uint8_t le[2] = {(uint8_t)(w & 0xFF), (uint8_t)((w >> 8) & 0xFF)};
    return bbuf_append(b, le, 2);
}

void bbuf_free(BBuf* b) {
    if (!b) return;
    if (b->data) {
        volatile uint8_t* v = b->data;
        for (size_t i = 0; i < b->cap; i++) v[i] = 0;
        free(b->data);
    }
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}
