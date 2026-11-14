#include "bcvm.h"
#include "platform.h"
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdbool.h>

const char* _bc_str_cstr(const BcString* s);

/* ===== Pool string sealing (at-rest encryption) =====
   Static strings (and proc names, which live in the pool) are XOR-sealed
   in memory as soon as a module loads. The key is rolled once per run;
   _bc_str_cstr decrypts on the fly into a rotating scratch ring, wiped on
   reuse, so plaintext never rests in the heap. */

static uint8_t g_sealkey[16];
static int g_sealkey_ready = 0;

static uint8_t seal_keystream(size_t i) {
    return (uint8_t)(g_sealkey[i & 15] ^ (uint8_t)(i * 31 + 0x5B) ^ (uint8_t)(i >> 5));
}

void _bc_strings_init_key(void) {
    if (g_sealkey_ready) return;
    uint64_t seed = (uint64_t)platform_time_ms();
    seed ^= (uint64_t)(uintptr_t)&g_sealkey;
    seed ^= (uint64_t)(uintptr_t)&_bc_strings_init_key << 21;
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    for (int i = 0; i < 16; i++) {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        g_sealkey[i] = (uint8_t)(seed >> 33);
    }
    g_sealkey_ready = 1;
}

void _bc_str_seal(BcString* s) {
    if (!s || s->sealed || s->len == 0) return;
    if (!g_sealkey_ready) _bc_strings_init_key();
    for (size_t i = 0; i < s->len; i++) s->data[i] ^= seal_keystream(i);
    s->sealed = 1;
}

void _bc_wipe_free(void* p, size_t n) {
    if (!p) return;
    volatile unsigned char* v = (volatile unsigned char*)p;
    while (n--) *v++ = 0;
    free(p);
}

void _bc_code_seal(Bytecode* bc) {
    if (!bc || !bc->code || bc->code_sealed) return;
    if (!g_sealkey_ready) _bc_strings_init_key();
    for (uint32_t i = 0; i < bc->code_size; i++)
        bc->code[i] ^= seal_keystream(i);
    bc->code_sealed = 1;
}

void _bc_code_unseal(Bytecode* bc) {
    if (!bc || !bc->code) return;
    if (!bc->code_sealed) return;
    for (uint32_t i = 0; i < bc->code_size; i++)
        bc->code[i] ^= seal_keystream(i);
    bc->code_sealed = 0;
}

/* ===== Strings ===== */

static BcString* str_new_len(const char* s, size_t len) {
    BcString* st = (BcString*)calloc(1, sizeof(BcString));
    if (!st) return NULL;
    st->cap = len + 1;
    st->len = len;
    st->refcount = 1;
    st->data = (char*)calloc(st->cap, 1);
    if (!st->data) { free(st); return NULL; }
    if (s && len) memcpy(st->data, s, len);
    st->data[st->len] = '\0';
    return st;
}

static void str_incref(BcString* s){
    if (s) s->refcount++;
}

static void str_decref(BcString* s){
    if (!s) return;
    if (--s->refcount <= 0){
        if (s->data) memset(s->data, 0, s->cap); /* never leave freed plaintext behind */
        free(s->data);
        free(s);
    }
}

void _bc_str_unref(BcString* s){
    str_decref(s);
}

BcString* _bc_str_from_c(const char* s){
    if (!s) return str_new_len("", 0);
    size_t len = strlen(s);
    return str_new_len(s, len);
}

BcString* _bc_str_concat(const BcString* a, const BcString* b){
    if (!a) return NULL;
    const char* ad = _bc_str_cstr(a);
    BcString* r = str_new_len(ad, a->len);
    if (!r) return NULL;
    if (b && b->len){
        const char* bd = _bc_str_cstr(b); /* ring slot: ad stays valid (24 slots) */
        char* nd = (char*)realloc(r->data, r->len + b->len + 1);
        if (!nd){ str_decref(r); return NULL; }
        r->data = nd;
        memcpy(r->data + r->len, bd, b->len);
        r->len += b->len;
        r->data[r->len] = '\0';
    }
    return r;
}

size_t _bc_str_len(const BcString* s){ return s ? s->len : 0; }

/* Decryption scratch ring: each _bc_str_cstr call gets its own slot, so
   several strings can be live in one expression (printf("%s %s", a, b)).
   Slots are wiped just before reuse and at quiescent points; leftover
   plaintext lives only until the beacon sleeps or the ring wraps. The VM
   is single-threaded, so no locking is needed. */
#define STR_RING 24

static char* g_ring_buf[STR_RING];
static size_t g_ring_cap[STR_RING];
static unsigned g_ring_i;

const char* _bc_str_cstr(const BcString* s){
    if (!s) return "";
    if (!s->sealed) return s->data;
    if (!g_sealkey_ready) _bc_strings_init_key();
    unsigned slot = g_ring_i++ % STR_RING;
    size_t need = s->len + 1;
    if (g_ring_cap[slot] < need) {
        size_t ncap = need < 64 ? 64 : need;
        char* nb = (char*)realloc(g_ring_buf[slot], ncap);
        if (!nb) return "";
        g_ring_buf[slot] = nb;
        g_ring_cap[slot] = ncap;
    }
    char* out = g_ring_buf[slot];
    memset(out, 0, g_ring_cap[slot]); /* wipe previous plaintext */
    const char* d = s->data;
    for (size_t i = 0; i < s->len; i++) out[i] = d[i] ^ seal_keystream(i);
    out[s->len] = '\0';
    return out;
}

void _bc_strings_ring_wipe(void) {
    /* Quiescent point (beacon sleep / poll wait): recent decryptions must
       not stay in the heap as cleartext while the implant idles. */
    for (unsigned i = 0; i < STR_RING; i++) {
        if (g_ring_buf[i]) memset(g_ring_buf[i], 0, g_ring_cap[i]);
    }
}

/* ===== Bytes ===== */

static BcBytes* bytes_new_len(const void* data, size_t len){
    BcBytes* b = (BcBytes*)calloc(1, sizeof(BcBytes));
    if (!b) return NULL;
    b->cap = len ? len : 1;
    b->len = len;
    b->refcount = 1;
    b->data = (unsigned char*)calloc(b->cap, 1);
    if (!b->data){ free(b); return NULL; }
    if (data && len) memcpy(b->data, data, len);
    return b;
}

static void bytes_incref(BcBytes* b){
    if (b) b->refcount++;
}

static void bytes_decref(BcBytes* b){
    if (!b) return;
    if (--b->refcount <= 0){
        if (b->data) memset(b->data, 0, b->cap);
        free(b->data);
        free(b);
    }
}

BcBytes* _bc_bytes_new_len(const void* data, size_t len){
    return bytes_new_len(data, len);
}

BcBytes* _bc_bytes_concat(const BcBytes* a, const BcBytes* b){
    if (!a) return NULL;
    BcBytes* r = bytes_new_len(a->data, a->len);
    if (!r) return NULL;
    if (b && b->len){
        size_t need = r->len + b->len;
        if (need > r->cap){
            size_t ncap = (need * 3) / 2 + 8;
            unsigned char* nd = (unsigned char*)realloc(r->data, ncap);
            if (!nd){ bytes_decref(r); return NULL; }
            r->data = nd;
            r->cap = ncap;
        }
        memcpy(r->data + r->len, b->data, b->len);
        r->len += b->len;
    }
    return r;
}

size_t _bc_bytes_len(const BcBytes* b){ return b ? b->len : 0; }
const unsigned char* _bc_bytes_data(const BcBytes* b){ return b ? b->data : NULL; }

/* ===== Value constructors ===== */

Value _bc_make_nil(void){
    Value v; v.type = VAL_NIL; return v;
}
Value _bc_make_bool_true(void){
    Value v; v.type = VAL_BOOL; v.as.b = true; return v;
}
Value _bc_make_bool_false(void){
    Value v; v.type = VAL_BOOL; v.as.b = false; return v;
}
Value _bc_make_int(int64_t i){
    Value v; v.type = VAL_INT; v.as.i = i; return v;
}
Value _bc_make_float(double f){
    Value v; v.type = VAL_FLOAT; v.as.f = f; return v;
}
Value _bc_make_string(const char* s, size_t len){
    Value v; v.type = VAL_STRING; v.as.s = str_new_len(s, len); return v;
}
Value _bc_make_bytes(const void* data, size_t len){
    Value v; v.type = VAL_BYTES; v.as.by = bytes_new_len(data, len); return v;
}

/* ===== Generic helpers ===== */

bool value_to_bool(const Value* v, bool* out){
    if (!v || !out) return false;
    switch (v->type){
        case VAL_BOOL:   *out = v->as.b; return true;
        case VAL_INT:    *out = (v->as.i != 0); return true;
        case VAL_FLOAT:  *out = (v->as.f != 0.0); return true;
        case VAL_STRING: *out = (v->as.s && v->as.s->len > 0); return true;
        case VAL_BYTES:  *out = (v->as.by && v->as.by->len > 0); return true;
        case VAL_NIL:    *out = false; return true;
        default: return false;
    }
}

bool value_copy(Value* dst, const Value* src){
    if (!dst || !src) return false;
    *dst = *src;
    switch (src->type){
        case VAL_STRING: if (src->as.s) str_incref(src->as.s); break;
        case VAL_BYTES:  if (src->as.by) bytes_incref(src->as.by); break;
        default: break;
    }
    return true;
}

void value_free(Value* v){
    if (!v) return;
    switch (v->type){
        case VAL_STRING:
            if (v->as.s) str_decref(v->as.s);
            break;
        case VAL_BYTES:
            if (v->as.by) bytes_decref(v->as.by);
            break;
        default:
            break;
    }
    v->type = VAL_NIL;
}

void value_print(const Value* v){
    if (!v){ printf("nil"); return; }
    switch (v->type){
        case VAL_NIL:   printf("nil"); break;
        case VAL_BOOL:  printf(v->as.b ? "true" : "false"); break;
        case VAL_INT:   printf("%lld", (long long)v->as.i); break;
        case VAL_FLOAT: printf("%.9g", v->as.f); break;
        case VAL_STRING:
            if (v->as.s && v->as.s->data) printf("%s", _bc_str_cstr(v->as.s));
            else printf("(str:null)");
            break;
        case VAL_BYTES: {
            const size_t max_dump = 32;
            printf("<bytes len=%zu ", v->as.by ? v->as.by->len : 0u);
            printf("[");
            if (v->as.by && v->as.by->data){
                size_t n = v->as.by->len < max_dump ? v->as.by->len : max_dump;
                for (size_t i=0;i<n;i++){
                    if (i) printf(" ");
                    printf("%02X", (unsigned)v->as.by->data[i]);
                }
                if (v->as.by->len > max_dump) printf(" ...");
            }
            printf("]>");
        } break;
        default:
            printf("?");
    }
}
