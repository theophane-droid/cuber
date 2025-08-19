#include "vm_internal.h"
#include <ctype.h>

/* --------- Config list helpers ---------- */

struct CfgEnt* cfg_find(struct VM* vm, uint32_t cat, uint32_t key){
    for (struct CfgEnt* e = vm->cfg_head; e; e = e->next)
        if (e->cat==cat && e->key==key) return e;
    return NULL;
}

int cfg_set(struct VM* vm, uint32_t cat, uint32_t key, const char* s, size_t n){
    struct CfgEnt* e = cfg_find(vm, cat, key);
    if (!e){
        e = (struct CfgEnt*)malloc(sizeof(*e));
        if (!e) return -1;
        e->cat=cat; e->key=key; e->val=NULL; e->next = vm->cfg_head;
        vm->cfg_head = e;
    }
    if (e->val){ free(e->val); e->val=NULL; }
    if (s){
        e->val = (char*)malloc(n+1);
        if (!e->val) return -1;
        memcpy(e->val, s, n);
        e->val[n] = '\0';
    }
    return 0;
}

int cfg_get(struct VM* vm, uint32_t cat, uint32_t key, const char** out_str, size_t* out_len){
    struct CfgEnt* e = cfg_find(vm, cat, key);
    if (!e || !e->val) return -1;
    *out_str = e->val; *out_len = strlen(e->val);
    return 0;
}

int cfg_del(struct VM* vm, uint32_t cat, uint32_t key){
    struct CfgEnt* prev=NULL;
    for (struct CfgEnt* e = vm->cfg_head; e; prev=e, e=e->next){
        if (e->cat==cat && e->key==key){
            if (prev) prev->next = e->next; else vm->cfg_head = e->next;
            if (e->val) free(e->val);
            free(e);
            return 0;
        }
    }
    return -1;
}

void cfg_clear(struct VM* vm){
    struct CfgEnt* e = vm->cfg_head;
    while (e){
        struct CfgEnt* n = e->next;
        if (e->val) free(e->val);
        free(e);
        e = n;
    }
    vm->cfg_head = NULL;
}

/* ---------- Fail-fast policy ---------- */

static int parse_bool_str(const char* s){
    if (!s || !*s) return 0;
    while (*s==' ' || *s=='\t' || *s=='\r' || *s=='\n') s++;
    char* end=NULL;
    long v = strtol(s, &end, 10);
    if (end && end!=s){
        return v!=0;
    }
    char buf[16]; size_t i=0;
    for (; s[i] && i<sizeof(buf)-1; ++i) buf[i] = (char)tolower((unsigned char)s[i]);
    buf[i]='\0';
    if (!strcmp(buf,"true") || !strcmp(buf,"yes") || !strcmp(buf,"on")) return 1;
    if (!strcmp(buf,"false") || !strcmp(buf,"no") || !strcmp(buf,"off")) return 0;
    return 1;
}

int vm_should_failfast(struct VM* vm){
    struct CfgEnt* e = cfg_find(vm, BCVM_CFGCAT_VMRT, BCVM_CFGKEY_NOFL);
    if (!e || !e->val) return 1;
    return parse_bool_str(e->val) ? 0 : 1;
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
