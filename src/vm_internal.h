#ifndef VM_INTERNAL_H
#define VM_INTERNAL_H

#include "bcvm.h"
#include "bytecode.h"
#include "host.h"
#include "policy.h"

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>

/* ====== Forward decls from value.c ====== */
typedef struct BcString BcString;
void value_free(Value* v);
bool value_to_bool(const Value* v, bool* out);
Value _bc_make_nil(void);
Value _bc_make_bool_true(void);
Value _bc_make_bool_false(void);
Value _bc_make_int(int64_t i);
Value _bc_make_float(double f);
Value _bc_make_string(const char* s, size_t len);
BcString* _bc_str_from_c(const char* s);
BcString* _bc_str_concat(const BcString* a, const BcString* b);
size_t _bc_str_len(const BcString* s);
const char* _bc_str_cstr(const BcString* s);

/* ====== Config category/key for error policy ======
   cat  = 'VMRT' (0x564D5254)
   key  = 'NOFL' (0x4E4F464C)
*/
#define BCVM_CFGCAT_VMRT  (0x564D5254u)
#define BCVM_CFGKEY_NOFL  (0x4E4F464Cu)

/* ====== Internal config entry ====== */
struct CfgEnt {
    uint32_t cat;
    uint32_t key;
    char*    val;   /* heap UTF-8, NULL allowed */
    struct CfgEnt* next;
};

/* ====== VM struct (internal) ====== */
struct VM {
    const Bytecode* bc;
    Host*   host;
    Policy* policy;

    Value   stack[BCVM_MAX_STACK];
    int     sp;

    Value   globals[BCVM_MAX_GLOBALS];

    const uint8_t* ip;
    const uint8_t* code_end;

    int     last_error;

    /* Config store (linked list) */
    struct CfgEnt* cfg_head;
};

/* ====== Config helpers ====== */
struct CfgEnt* cfg_find(struct VM* vm, uint32_t cat, uint32_t key);
int  cfg_set (struct VM* vm, uint32_t cat, uint32_t key, const char* s, size_t n);
int  cfg_get (struct VM* vm, uint32_t cat, uint32_t key, const char** out_str, size_t* out_len);
int  cfg_del (struct VM* vm, uint32_t cat, uint32_t key);
void cfg_clear(struct VM* vm);

/* Error helpers */
void set_error(struct VM* vm, int code);
int  vm_last_error(struct VM* vm);
void vm_set_error(struct VM* vm, int code);

/* Fail-fast policy: returns 1 if VM must stop on error, 0 if it should continue (nofail) */
int  vm_should_failfast(struct VM* vm);

/* Public life-cycle (implemented in vm_exec.c) */
VM* vm_create(const Bytecode* bc, Host* host, Policy* policy);
void vm_destroy(VM* vm);
int vm_execute(VM* vm, int max_steps);

/* Core step (implemented in vm_core.c) */
int vm_step_once(struct VM* vm);

/* Stack helpers */
bool vm_push(struct VM* vm, Value v);
bool vm_pop (struct VM* vm, Value* out);
bool vm_peek(struct VM* vm, int idx, Value* out);
int push_val(struct VM* vm, Value v);

#endif /* VM_INTERNAL_H */
