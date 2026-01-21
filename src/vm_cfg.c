#include "vm_internal.h"
#include <ctype.h>

/* --------- Config list helpers (typed Values) ---------- */

static int value_to_int64(const Value* v, int64_t* out){
    if (!v || !out) return -1;
    if (v->type == VAL_INT){ *out = v->as.i; return 0; }
    if (v->type == VAL_BOOL){ *out = v->as.b ? 1 : 0; return 0; }
    if (v->type == VAL_FLOAT){ *out = (int64_t)v->as.f; return 0; }
    if (v->type == VAL_STRING){
        const char* s = _bc_str_cstr(v->as.s);
        if (!s) return -1;
        char* end=NULL;
        long long x = strtoll(s, &end, 10);
        if (end && end!=s){ *out = (int64_t)x; return 0; }
        return -1;
    }
    return -1;
}

static int value_to_bool_cfg(const Value* v, bool* out){
    if (!v || !out) return -1;
    if (v->type == VAL_BOOL){ *out = v->as.b; return 0; }
    int64_t i=0;
    if (value_to_int64(v, &i)==0){ *out = (i!=0); return 0; }
    if (v->type == VAL_STRING){
        const char* s = _bc_str_cstr(v->as.s);
        if (!s || !*s){ *out=false; return 0; }
        while (*s==' ' || *s=='\t' || *s=='\r' || *s=='\n') s++;
        char buf[16]; size_t k=0;
        for (; s[k] && k<sizeof(buf)-1; ++k) buf[k] = (char)tolower((unsigned char)s[k]);
        buf[k]='\0';
        if (!strcmp(buf,"true") || !strcmp(buf,"yes") || !strcmp(buf,"on")){ *out=true; return 0; }
        if (!strcmp(buf,"false") || !strcmp(buf,"no") || !strcmp(buf,"off")){ *out=false; return 0; }
        *out=true; return 0;
    }
    return -1;
}

static void apply_policy_cfg(struct VM* vm, uint32_t key, const Value* v){
    if (!vm || !vm->policy || !v) return;
    Policy* p = vm->policy;
    bool b=false;
    int64_t i=0;

    switch (key){
        case BCVM_CFGKEY_NET:
            if (value_to_bool_cfg(v, &b)==0) p->allow_network = b;
            break;
        case BCVM_CFGKEY_PROC:
            if (value_to_bool_cfg(v, &b)==0) p->allow_process = b;
            break;
        case BCVM_CFGKEY_FS:
            if (value_to_bool_cfg(v, &b)==0) p->allow_fs = b;
            break;
        case BCVM_CFGKEY_TLSI:
            if (value_to_bool_cfg(v, &b)==0) p->allow_insecure_tls = b;
            break;
        case BCVM_CFGKEY_LOOP:
            if (value_to_bool_cfg(v, &b)==0) p->restrict_loopback_only = b;
            break;
        case BCVM_CFGKEY_STEP:
            if (value_to_int64(v, &i)==0) p->max_steps = (int)i;
            break;
        case BCVM_CFGKEY_FFI:
            if (value_to_bool_cfg(v, &b)==0) p->allow_ffi = b;
            break;
        case BCVM_CFGKEY_STAK:
            if (value_to_int64(v, &i)==0) p->max_stack = (int)i;
            break;
        case BCVM_CFGKEY_FSRT:
            if (v->type == VAL_STRING){
                const char* s = _bc_str_cstr(v->as.s);
                if (s){
                    if (p->fs_root) free(p->fs_root);
                    p->fs_root = strdup(s);
                }
            }
            break;
        default:
            break;
    }
}

struct CfgEnt* cfg_find(struct VM* vm, uint32_t cat, uint32_t key){
    for (struct CfgEnt* e = vm->cfg_head; e; e = e->next)
        if (e->cat==cat && e->key==key) return e;
    return NULL;
}

int cfg_set(struct VM* vm, uint32_t cat, uint32_t key, const Value* v){
    if (!vm || !v) return -1;
    struct CfgEnt* e = cfg_find(vm, cat, key);
    if (!e){
        e = (struct CfgEnt*)malloc(sizeof(*e));
        if (!e) return -1;
        e->cat = cat; e->key = key;
        e->val.type = VAL_NIL;
        e->next = vm->cfg_head;
        vm->cfg_head = e;
    } else {
        value_free(&e->val);
        e->val.type = VAL_NIL;
    }
    if (!value_copy(&e->val, v)){
        e->val.type = VAL_NIL;
        return -1;
    }

    /* Allow policy tuning through config entries */
    if (cat == BCVM_CFGCAT_POLY){
        apply_policy_cfg(vm, key, &e->val);
    }
    return 0;
}

int cfg_get(struct VM* vm, uint32_t cat, uint32_t key, Value* out_v){
    if (!vm || !out_v) return -1;
    struct CfgEnt* e = cfg_find(vm, cat, key);
    if (!e) return -1;
    value_free(out_v);
    out_v->type = VAL_NIL;
    return value_copy(out_v, &e->val) ? 0 : -1;
}

int cfg_del(struct VM* vm, uint32_t cat, uint32_t key){
    if (!vm) return -1;
    struct CfgEnt* prev=NULL;
    for (struct CfgEnt* e = vm->cfg_head; e; prev=e, e=e->next){
        if (e->cat==cat && e->key==key){
            if (prev) prev->next = e->next; else vm->cfg_head = e->next;
            value_free(&e->val);
            free(e);
            return 0;
        }
    }
    return -1;
}

void cfg_clear(struct VM* vm){
    if (!vm) return;
    struct CfgEnt* e = vm->cfg_head;
    while (e){
        struct CfgEnt* n = e->next;
        value_free(&e->val);
        free(e);
        e = n;
    }
    vm->cfg_head = NULL;
}

/* ---------- Fail-fast policy ----------
   cat='VMRT', key='NOFL' : when truthy -> do NOT fail fast
*/

int vm_should_failfast(struct VM* vm){
    if (!vm) return 1;
    struct CfgEnt* e = cfg_find(vm, BCVM_CFGCAT_VMRT, BCVM_CFGKEY_NOFL);
    if (!e) return 1;
    bool nofail=false;
    if (value_to_bool_cfg(&e->val, &nofail)!=0) return 1;
    return nofail ? 0 : 1;
}

/* ---------- Error reflection ---------- */

void set_error(struct VM* vm, int code){
    if (!vm) return;
    vm->last_error = code;
    Value v = _bc_make_int((int64_t)code);
    value_free(&vm->globals[0]);
    vm->globals[0] = v;
}

int vm_last_error(struct VM* vm){ return vm ? vm->last_error : -1; }
void vm_set_error(struct VM* vm, int code){ set_error(vm, code); }
