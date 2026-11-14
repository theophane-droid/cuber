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
typedef struct BcBytes  BcBytes;
void value_free(Value* v);
bool value_to_bool(const Value* v, bool* out);
Value _bc_make_nil(void);
Value _bc_make_bool_true(void);
Value _bc_make_bool_false(void);
Value _bc_make_int(int64_t i);
Value _bc_make_float(double f);
Value _bc_make_string(const char* s, size_t len);
Value _bc_make_bytes(const void* data, size_t len);
BcString* _bc_str_from_c(const char* s);
BcString* _bc_str_concat(const BcString* a, const BcString* b);
size_t _bc_str_len(const BcString* s);
const char* _bc_str_cstr(const BcString* s);

BcBytes* _bc_bytes_new_len(const void* data, size_t len);
BcBytes* _bc_bytes_concat(const BcBytes* a, const BcBytes* b);
size_t _bc_bytes_len(const BcBytes* b);
const unsigned char* _bc_bytes_data(const BcBytes* b);

/* ====== Config category/key for error policy ======
   cat  = 'VMRT' (0x564D5254)
   key  = 'NOFL' (0x4E4F464C)
*/
#define BCVM_CFGCAT_VMRT  (0x564D5254u)
#define BCVM_CFGKEY_NOFL  (0x4E4F464Cu)

/* ====== Config category/key for Policy tuning ======
   cat  = 'POLY' (0x504F4C59)
   keys = fourcc: 'NET ', 'PROC', 'FS  ', 'FSRT', 'FFI ', 'TLSI', 'LOOP', 'STEP', 'STAK'
*/
#define BCVM_CFGCAT_POLY  (0x504F4C59u)
#define BCVM_CFGKEY_NET   (0x4E455420u) /* 'NET ' */
#define BCVM_CFGKEY_PROC  (0x50524F43u) /* 'PROC' */
#define BCVM_CFGKEY_FS    (0x46532020u) /* 'FS  ' */
#define BCVM_CFGKEY_FSRT  (0x46535254u) /* 'FSRT' */
#define BCVM_CFGKEY_FFI   (0x46464920u) /* 'FFI ' */
#define BCVM_CFGKEY_TLSI  (0x544C5349u) /* 'TLSI' */
#define BCVM_CFGKEY_LOOP  (0x4C4F4F50u) /* 'LOOP' */
#define BCVM_CFGKEY_STEP  (0x53544550u) /* 'STEP' */
#define BCVM_CFGKEY_STAK  (0x5354414Bu) /* 'STAK' */

/* ====== Internal config entry ====== */
struct CfgEnt {
    uint32_t cat;
    uint32_t key;
    Value    val;   /* stored value (deep-copied) */
    struct CfgEnt* next;
};

/* ====== Procedures ====== */
#define BCVM_MAX_PROCS    256
#define BCVM_MAX_FRAMES    64

struct ProcEnt {
    uint16_t id;
    uint8_t  argc;
    uint32_t addr;   /* absolute offset in code */
    const Bytecode* bc; /* module bytecode (NULL => vm->bc) */
    Bytecode* owned_bc; /* owned module to free on overwrite/del */
    uint16_t name_str; /* string-pool index of the proc name in bc (0xFFFF = unnamed) */
    uint8_t  used;   /* 0 empty, 1 used, 2 tombstone */
};

struct CallFrame {
    uint16_t proc_id;
    uint8_t  argc;
    uint32_t ret_off;   /* absolute offset in code to resume */
    int      base_sp;   /* sp at entry (after args removed) */
    const Bytecode* caller_bc;
    uint8_t  discard_ret; /* if set, RET does not push (status,result) */
    uint8_t  hook_ret;    /* FFI dispatch-hook frame: RET pushes the result
                             only (no status word), matching the hostcall
                             push convention of ffi.call */
    uint8_t  hook_slot;   /* hook table slot + 1 while this frame runs
                             (0 = not a hook frame); used to drop the hook
                             reentrancy depth on return */
};

/* ====== VM checkpoints ======
   Used to snapshot/restore VM state defensively (stack/globals/config/policy)
   when running untrusted procedures/modules.
*/

enum {
    VM_CKPT_F_STACK   = 1,
    VM_CKPT_F_GLOBALS = 2,
    VM_CKPT_F_CFG     = 4,
    VM_CKPT_F_ALL     = 0
};

struct VmCkpt {
    uint32_t id;
    uint8_t  flags; /* 0 => ALL */
    /* stack snapshot */
    Value stack[BCVM_MAX_STACK];
    int   sp;
    /* globals snapshot */
    Value globals[BCVM_MAX_GLOBALS];
    /* config snapshot */
    struct CfgEnt* cfg_head;
    /* policy snapshot */
    Policy policy;      /* shallow copy of scalars */
    char*  policy_fs_root; /* owned duplicate */

    struct VmCkpt* prev;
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

    /* Procedure table */
    struct ProcEnt procs[BCVM_MAX_PROCS];

    /* Call frames */
    struct CallFrame frames[BCVM_MAX_FRAMES];
    int fp;

    /* Config store (linked list) */
    struct CfgEnt* cfg_head;

    /* Checkpoint stack */
    struct VmCkpt* ckpt_head;
    uint32_t ckpt_next_id;

    /* Host hooks */
    int print_hook_depth;
};

/* ====== Config helpers ====== */
struct CfgEnt* cfg_find(struct VM* vm, uint32_t cat, uint32_t key);
int  cfg_set (struct VM* vm, uint32_t cat, uint32_t key, const Value* v);
int  cfg_get (struct VM* vm, uint32_t cat, uint32_t key, Value* out_v);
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

/* Switch the executing module (seals the outgoing bytecode, unseals the
   incoming one — see src/vm_core.c). */
void vm_set_module(struct VM* vm, const Bytecode* target);

/* Core step (implemented in vm_core.c) */
int vm_step_once(struct VM* vm);

/* ====== Checkpoints ====== */
uint32_t vm_ckpt_push(struct VM* vm, uint8_t flags);
int      vm_ckpt_commit(struct VM* vm, uint32_t id);
int      vm_ckpt_rollback(struct VM* vm, uint32_t id);
void     vm_ckpt_clear(struct VM* vm);

/* Checkpoint helpers (implemented in vm_ckpt.c) */
uint32_t vm_ckpt_push(struct VM* vm, uint8_t flags);
int      vm_ckpt_commit(struct VM* vm, uint32_t id);
int      vm_ckpt_rollback(struct VM* vm, uint32_t id);
void     vm_ckpt_clear(struct VM* vm);

/* Stack helpers */
bool vm_push(struct VM* vm, Value v);
bool vm_pop (struct VM* vm, Value* out);
bool vm_peek(struct VM* vm, int idx, Value* out);
int push_val(struct VM* vm, Value v);

#endif /* VM_INTERNAL_H */