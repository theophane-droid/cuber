#include "bcvm.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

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

static void str_incref(BcString* s) {
    if (s) s->refcount++;
}

static void str_decref(BcString* s) {
    if (!s) return;
    if (--s->refcount <= 0) {
        free(s->data);
        free(s);
    }
}

static bool str_append(BcString** ps, const char* s, size_t len) {
    BcString* st = *ps;
    if (!st) return false;
    size_t need = st->len + len + 1;
    if (need > st->cap) {
        size_t newcap = (need * 3) / 2 + 8;
        char* nd = (char*)realloc(st->data, newcap);
        if (!nd) return false;
        st->data = nd;
        st->cap = newcap;
    }
    memcpy(st->data + st->len, s, len);
    st->len += len;
    st->data[st->len] = '\0';
    return true;
}

void value_print(const Value* v) {
    switch (v->type) {
        case VAL_NIL:   printf("nil"); break;
        case VAL_BOOL:  printf(v->as.b ? "true" : "false"); break;
        case VAL_INT:   printf("%lld", (long long)v->as.i); break;
        case VAL_FLOAT: printf("%g", v->as.f); break;
        case VAL_STRING: if (v->as.s && v->as.s->data) printf("\"%s\"", v->as.s->data); else printf("\"\""); break;
        default: printf("?");
    }
}

bool value_copy(Value* dst, const Value* src) {
    if (!dst || !src) return false;
    *dst = *src;
    if (src->type == VAL_STRING && src->as.s) {
        str_incref(src->as.s);
    }
    return true;
}

void value_free(Value* v) {
    if (!v) return;
    if (v->type == VAL_STRING && v->as.s) {
        str_decref(v->as.s);
        v->as.s = NULL;
    }
    v->type = VAL_NIL;
}

bool value_to_bool(const Value* v, bool* out) {
    if (!v || !out) return false;
    switch (v->type) {
        case VAL_BOOL: *out = v->as.b; return true;
        case VAL_INT: *out = (v->as.i != 0); return true;
        case VAL_FLOAT: *out = (v->as.f != 0.0); return true;
        case VAL_STRING: *out = (v->as.s && v->as.s->len > 0); return true;
        case VAL_NIL: *out = false; return true;
        default: return false;
    }
}

/* Helpers to construct values */
static Value make_nil() { Value v; v.type = VAL_NIL; return v; }
static Value make_bool(bool b){ Value v; v.type = VAL_BOOL; v.as.b = b; return v; }
static Value make_int(int64_t i){ Value v; v.type = VAL_INT; v.as.i = i; return v; }
static Value make_float(double f){ Value v; v.type = VAL_FLOAT; v.as.f = f; return v; }
static Value make_string(const char* s, size_t len){ Value v; v.type = VAL_STRING; v.as.s = str_new_len(s, len); return v; }

/* Expose constructors for other compilation units through weak linkage by name to avoid header bloat */
Value _bc_make_nil(void);
Value _bc_make_bool_true(void);
Value _bc_make_bool_false(void);
Value _bc_make_int(int64_t i);
Value _bc_make_float(double f);
Value _bc_make_string(const char* s, size_t len);

Value _bc_make_nil(void){ return make_nil(); }
Value _bc_make_bool_true(void){ return make_bool(true); }
Value _bc_make_bool_false(void){ return make_bool(false); }
Value _bc_make_int(int64_t i){ return make_int(i); }
Value _bc_make_float(double f){ return make_float(f); }
Value _bc_make_string(const char* s, size_t len){ return make_string(s, len); }

/* String utilities for other units */
BcString* _bc_str_from_c(const char* s);
BcString* _bc_str_concat(const BcString* a, const BcString* b);
size_t _bc_str_len(const BcString* s);
const char* _bc_str_cstr(const BcString* s);

BcString* _bc_str_from_c(const char* s) {
    if (!s) return str_new_len("", 0);
    size_t len = strlen(s);
    return str_new_len(s, len);
}

BcString* _bc_str_concat(const BcString* a, const BcString* b) {
    if (!a) return NULL;
    BcString* r = str_new_len(a->data, a->len);
    if (!r) return NULL;
    if (b) str_append(&r, b->data, b->len);
    return r;
}
size_t _bc_str_len(const BcString* s){ return s ? s->len : 0; }
const char* _bc_str_cstr(const BcString* s){ return s ? s->data : ""; }

