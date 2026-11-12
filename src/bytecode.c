
#include "bcvm.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static BcString* str_from_file(const uint8_t** p, const uint8_t* end) {
    uint32_t len;
    if (!rd_u32(p, end, &len)) return NULL;
    if (*p + len > end) return NULL;
    BcString* s = (BcString*)calloc(1, sizeof(BcString));
    if (!s) return NULL;
    s->len = len;
    s->cap = len + 1;
    s->refcount = 1;
    s->data = (char*)calloc(s->cap, 1);
    if (!s->data) { free(s); return NULL; }
    memcpy(s->data, *p, len);
    s->data[len] = '\0';
    *p += len;
    return s;
}

bool bc_load_file(const char* path, Bytecode* out) {
    memset(out, 0, sizeof(*out));
    FILE* f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "bc_load_file: cannot open %s\n", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return false; }
    uint8_t* buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) { fclose(f); return false; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return false; }
    fclose(f);

    const uint8_t* p = buf;
    const uint8_t* end = buf + sz;

    uint32_t magic;
    if (!rd_u32(&p, end, &magic) || magic != BCVM_MAGIC) { free(buf); return false; }
    out->magic = magic;
    if (!rd_u8(&p, end, &out->version)) { free(buf); return false; }
    if (!rd_u8(&p, end, &out->flags)) { free(buf); return false; }
    if (!rd_u16(&p, end, &out->n_ints)) { free(buf); return false; }
    if (!rd_u16(&p, end, &out->n_floats)) { free(buf); return false; }
    if (!rd_u16(&p, end, &out->n_strings)) { free(buf); return false; }
    if (!rd_u16(&p, end, &out->n_globals)) { free(buf); return false; }
    if (!rd_u32(&p, end, &out->code_size)) { free(buf); return false; }

    out->int_pool = NULL; out->float_pool = NULL; out->str_pool = NULL; out->code = NULL;

    if (out->n_ints) {
        out->int_pool = (int64_t*)calloc(out->n_ints, sizeof(int64_t));
        if (!out->int_pool) { free(buf); return false; }
        for (uint16_t i=0;i<out->n_ints;i++){
            if (!rd_i64(&p, end, &out->int_pool[i])) { free(buf); return false; }
        }
    }
    if (out->n_floats) {
        out->float_pool = (double*)calloc(out->n_floats, sizeof(double));
        if (!out->float_pool) { free(buf); return false; }
        for (uint16_t i=0;i<out->n_floats;i++){
            if (!rd_f64(&p, end, &out->float_pool[i])) { free(buf); return false; }
        }
    }
    if (out->n_strings) {
        out->str_pool = (BcString**)calloc(out->n_strings, sizeof(BcString*));
        if (!out->str_pool) { free(buf); return false; }
        for (uint16_t i=0;i<out->n_strings;i++){
            BcString* s = str_from_file(&p, end);
            if (!s) { free(buf); return false; }
            out->str_pool[i] = s;
        }
    }

    if (out->code_size) {
        if (p + out->code_size > end) { free(buf); return false; }
        out->code = (uint8_t*)malloc(out->code_size);
        if (!out->code) { free(buf); return false; }
        memcpy(out->code, p, out->code_size);
        p += out->code_size;
    }

    free(buf);
    return true;
}

bool bc_load_mem(const uint8_t* buf, size_t sz, Bytecode* out){
    memset(out, 0, sizeof(*out));
    const uint8_t* p = buf;
    const uint8_t* end = buf + sz;

    uint32_t magic;
    if (!rd_u32(&p, end, &magic) || magic != BCVM_MAGIC) return false;
    out->magic = magic;

    if (!rd_u8(&p, end, &out->version)) goto fail;
    if (!rd_u8(&p, end, &out->flags)) goto fail;
    if (!rd_u16(&p, end, &out->n_ints)) goto fail;
    if (!rd_u16(&p, end, &out->n_floats)) goto fail;
    if (!rd_u16(&p, end, &out->n_strings)) goto fail;
    if (!rd_u16(&p, end, &out->n_globals)) goto fail;
    if (!rd_u32(&p, end, &out->code_size)) goto fail;

    if (out->n_ints) {
        out->int_pool = (int64_t*)calloc(out->n_ints, sizeof(int64_t));
        if (!out->int_pool) goto fail;
        for (uint16_t i=0;i<out->n_ints;i++){
            if (!rd_i64(&p, end, &out->int_pool[i])) goto fail;
        }
    }
    if (out->n_floats) {
        out->float_pool = (double*)calloc(out->n_floats, sizeof(double));
        if (!out->float_pool) goto fail;
        for (uint16_t i=0;i<out->n_floats;i++){
            if (!rd_f64(&p, end, &out->float_pool[i])) goto fail;
        }
    }
    if (out->n_strings) {
        out->str_pool = (BcString**)calloc(out->n_strings, sizeof(BcString*));
        if (!out->str_pool) goto fail;
        for (uint16_t i=0;i<out->n_strings;i++){
            BcString* s = str_from_file(&p, end);
            if (!s) goto fail;
            out->str_pool[i] = s;
        }
    }
    if (out->code_size) {
        if (p + out->code_size > end) goto fail;
        out->code = (uint8_t*)malloc(out->code_size);
        if (!out->code) goto fail;
        memcpy(out->code, p, out->code_size);
        p += out->code_size;
    }
    return true;

fail:
    bc_free(out);
    return false;
}

void bc_free(Bytecode* bc) {
    if (!bc) return;
    free(bc->int_pool);
    free(bc->float_pool);
    if (bc->str_pool) {
        /* Each pool string carries one reference for the pool itself.
           Unloading the module drops only that reference: strings still held
           by values (globals, stack, proc args) stay valid until their own
           last reference goes away. This keeps module unload safe. */
        for (uint16_t i=0;i<bc->n_strings;i++){
            if (bc->str_pool[i]) {
                _bc_str_unref(bc->str_pool[i]);
            }
        }
        free(bc->str_pool);
    }
    free(bc->code);
    memset(bc, 0, sizeof(*bc));
}
