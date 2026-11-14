
#include "bcvm.h"
#include "util.h"
#include "platform.h"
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
    _bc_str_seal(s); /* pool strings never rest as plaintext in memory */
    *p += len;
    return s;
}

/* Format v2: optional proc-name map after the code section
   (u16 count, then u16 proc_id + u16 str_idx per entry). Tolerates absence:
   modules written by older tooling load with no names. */
static bool load_name_section(const uint8_t** p, const uint8_t* end, Bytecode* out) {
    if (*p + 2 > end) return true; /* no section: no names */
    uint16_t n;
    if (!rd_u16(p, end, &n)) return false;
    if (n == 0) return true;
    out->pn_proc = (uint16_t*)calloc(n, sizeof(uint16_t));
    out->pn_str = (uint16_t*)calloc(n, sizeof(uint16_t));
    if (!out->pn_proc || !out->pn_str) return false;
    for (uint16_t i = 0; i < n; i++) {
        uint16_t pid, sidx;
        if (!rd_u16(p, end, &pid) || !rd_u16(p, end, &sidx)) return false;
        if (sidx >= out->n_strings) continue; /* bogus entry: skip, keep count */
        out->pn_proc[i] = pid;
        out->pn_str[i] = sidx;
    }
    out->n_proc_names = n;
    return true;
}

int bc_proc_name_idx(const Bytecode* bc, uint16_t proc_id, uint16_t* out_str) {
    if (!bc || !bc->pn_proc || bc->n_proc_names == 0) return 0;
    for (uint16_t i = bc->n_proc_names; i > 0; i--) {
        if (bc->pn_proc[i - 1] == proc_id) {
            if (out_str) *out_str = bc->pn_str[i - 1];
            return 1;
        }
    }
    return 0;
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
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { _bc_wipe_free(buf, (size_t)sz); fclose(f); return false; }
    fclose(f);

    const uint8_t* p = buf;
    const uint8_t* end = buf + sz;

    uint32_t magic;
    if (!rd_u32(&p, end, &magic) || magic != BCVM_MAGIC) { _bc_wipe_free(buf, (size_t)sz); return false; }
    out->magic = magic;
    if (!rd_u8(&p, end, &out->version)) { _bc_wipe_free(buf, (size_t)sz); return false; }
    if (!rd_u8(&p, end, &out->flags)) { _bc_wipe_free(buf, (size_t)sz); return false; }
    if (!rd_u16(&p, end, &out->n_ints)) { _bc_wipe_free(buf, (size_t)sz); return false; }
    if (!rd_u16(&p, end, &out->n_floats)) { _bc_wipe_free(buf, (size_t)sz); return false; }
    if (!rd_u16(&p, end, &out->n_strings)) { _bc_wipe_free(buf, (size_t)sz); return false; }
    if (!rd_u16(&p, end, &out->n_globals)) { _bc_wipe_free(buf, (size_t)sz); return false; }
    if (!rd_u32(&p, end, &out->code_size)) { _bc_wipe_free(buf, (size_t)sz); return false; }

    out->int_pool = NULL; out->float_pool = NULL; out->str_pool = NULL; out->code = NULL;

    if (out->n_ints) {
        out->int_pool = (int64_t*)calloc(out->n_ints, sizeof(int64_t));
        if (!out->int_pool) { _bc_wipe_free(buf, (size_t)sz); return false; }
        for (uint16_t i=0;i<out->n_ints;i++){
            if (!rd_i64(&p, end, &out->int_pool[i])) { _bc_wipe_free(buf, (size_t)sz); return false; }
        }
    }
    if (out->n_floats) {
        out->float_pool = (double*)calloc(out->n_floats, sizeof(double));
        if (!out->float_pool) { _bc_wipe_free(buf, (size_t)sz); return false; }
        for (uint16_t i=0;i<out->n_floats;i++){
            if (!rd_f64(&p, end, &out->float_pool[i])) { _bc_wipe_free(buf, (size_t)sz); return false; }
        }
    }
    if (out->n_strings) {
        out->str_pool = (BcString**)calloc(out->n_strings, sizeof(BcString*));
        if (!out->str_pool) { _bc_wipe_free(buf, (size_t)sz); return false; }
        for (uint16_t i=0;i<out->n_strings;i++){
            BcString* s = str_from_file(&p, end);
            if (!s) { _bc_wipe_free(buf, (size_t)sz); return false; }
            out->str_pool[i] = s;
        }
    }

    if (out->code_size) {
        if (p + out->code_size > end) { _bc_wipe_free(buf, (size_t)sz); return false; }
        out->code = (uint8_t*)malloc(out->code_size);
        if (!out->code) { _bc_wipe_free(buf, (size_t)sz); return false; }
        memcpy(out->code, p, out->code_size);
        p += out->code_size;
    }
    if (out->version >= 2) {
        if (!load_name_section(&p, end, out)) { _bc_wipe_free(buf, (size_t)sz); return false; }
    }

    _bc_wipe_free(buf, (size_t)sz);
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
    if (out->version >= 2) {
        if (!load_name_section(&p, end, out)) goto fail;
    }
    return true;

fail:
    bc_free(out);
    return false;
}

void bc_free(Bytecode* bc) {
    if (!bc) return;
    if (bc->int_pool) memset(bc->int_pool, 0, (size_t)bc->n_ints * sizeof(int64_t));
    free(bc->int_pool);
    if (bc->float_pool) memset(bc->float_pool, 0, (size_t)bc->n_floats * sizeof(double));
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
    if (bc->code) memset(bc->code, 0, bc->code_size); /* stale code must not linger in freed heap */
    free(bc->code);
    if (bc->pn_proc) memset(bc->pn_proc, 0, (size_t)bc->n_proc_names * sizeof(uint16_t));
    if (bc->pn_str) memset(bc->pn_str, 0, (size_t)bc->n_proc_names * sizeof(uint16_t));
    free(bc->pn_proc);
    free(bc->pn_str);
    memset(bc, 0, sizeof(*bc));
}
