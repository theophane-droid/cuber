
#ifndef BCVM_H
#define BCVM_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* general configuration */
#define BCVM_MAGIC 0x4243564Du /* 'BCVM' */
#define BCVM_VERSION 2 /* v2 adds the proc-name map section after the code */
#define BCVM_MAX_STACK 1024
#define BCVM_MAX_GLOBALS 256
#define BCVM_MAX_HOSTCALL_ARGS 16
#define BCVM_MAX_SOCKETS 64

/* Value definition */
typedef enum {
    VAL_NIL = 0,
    VAL_BOOL,
    VAL_INT,
    VAL_FLOAT,
    VAL_STRING,
    VAL_BYTES
} ValueType;


typedef struct BcString {
    size_t len;
    size_t cap;
    int refcount;
    uint8_t sealed; /* 1 => data[] is XOR-sealed with the per-run pool key */
    char *data;
} BcString;

/* Pool string sealing: bytecode string pools are encrypted at rest in
   process memory with a key rolled at interpreter start, so a memory dump
   shows no plaintext static strings (proc names included: they live in the
   pool). Reads go through _bc_str_cstr, which decrypts into a small
   rotating scratch ring; plaintext only exists while a value is in use. */
void _bc_strings_init_key(void); /* seed the per-run key (idempotent) */
void _bc_str_seal(BcString* s); /* encrypt data[] at rest */
void _bc_strings_ring_wipe(void); /* zero the decrypt scratch ring (idle) */
void _bc_wipe_free(void* p, size_t n); /* overwrite then free (anti-dump) */

typedef struct BcBytes {
    size_t len;
    size_t cap;
    int refcount;
    unsigned char *data;
} BcBytes;

/* Reference-counted release of a string (module pools hold one reference). */
void _bc_str_unref(BcString* s);

typedef struct Value {
    ValueType type;
    union {
        int64_t i;
        double  f;
        bool    b;
        BcString *s;
        BcBytes  *by;
    } as;
} Value;

typedef struct Bytecode {
    uint32_t magic;
    uint8_t  version;
    uint8_t  flags;
    uint16_t n_ints;
    uint16_t n_floats;
    uint16_t n_strings;
    uint16_t n_globals;
    uint32_t code_size;
    int64_t *int_pool;
    double  *float_pool;
    BcString **str_pool;
    uint8_t *code;
    /* Format v2: proc-name map, parallel arrays proc_id -> string-pool index.
       Empty (NULL) for v1 modules. Names live in the string pool so they
       follow the same lifetime (and any pool-wide protection policy). */
    uint16_t n_proc_names;
    uint16_t *pn_proc;
    uint16_t *pn_str;
    uint8_t code_sealed; /* 1 => code section is XOR-sealed with the per-run key */
} Bytecode;

/* Look up the string-pool index of a proc's name in a module's name map.
   Returns 1 and stores the index in *out_str when found, 0 otherwise. */
int bc_proc_name_idx(const Bytecode* bc, uint16_t proc_id, uint16_t* out_str);

/* Same at-rest policy for module code: sealed whenever the module is not
   the one currently executing (imported jobs, suspended callers, beacon
   idle). Sealing is symmetric XOR, so unseal restores the exact image. */
void _bc_code_seal(Bytecode* bc);
void _bc_code_unseal(Bytecode* bc);

typedef enum BcErr {
    BCERR_OK = 0,
    BCERR_STEP_LIMIT = 1,
    BCERR_STACK_OVER = 2,
    BCERR_STACK_UNDER = 3,
    BCERR_CONST_OOB = 4,
    BCERR_CODE_OOB = 5,
    BCERR_TYPE = 6,
    BCERR_DIV_ZERO = 7,
    BCERR_HOSTCALL = 8,

    /* policy / IO errors */
    BCERR_POLICY_NET = 20,
    BCERR_POLICY_PROC = 21,
    BCERR_POLICY_FS = 22,
    BCERR_FS_PATH = 23,
    BCERR_NET_FAIL = 30,
    BCERR_FS_FAIL = 31,
    BCERR_PROC_FAIL = 32,

    BCERR_REGEX_UNAVAIL = 40,
    BCERR_UNSUPPORTED   = 41,

    /* memory */
    BCERR_OOM           = 60,

    /* procedures */
    BCERR_PROC_NOTFOUND   = 61,
    BCERR_PROC_BADARGS    = 62,
    BCERR_PROC_TABLE_FULL = 63,
    BCERR_PROC_STACK_OVER = 64,
    BCERR_PROC_NOFRAME    = 65,
    BCERR_PROC_OOB        = 66,

    /* bytecode import */
    BCERR_BC_FORMAT      = 67,
    BCERR_PROC_IMPORT    = 68,

    /* config */
    BCERR_CFG_NOTFOUND  = 50,
    BCERR_CFG_OVERFLOW  = 51
} BcErr;

/* Human-readable name of a BcErr code (static string, never NULL). */
const char* bcvm_errstr(int err);

 typedef struct VM VM;
typedef struct Host Host;
typedef struct Policy Policy;

VM* vm_create(const Bytecode* bc, Host* host, Policy* policy);
void vm_destroy(VM* vm);
int vm_proc_import(struct VM* vm, uint16_t id, uint8_t argc, const uint8_t* bc_blob, size_t bc_len);
/* Delete all registered procedures whose id is in [min_id, max_id].
   Returns the number of removed entries. Used to unload dynamic modules. */
int bcvm_proc_clear(struct VM* vm, uint16_t min_id, uint16_t max_id);


int vm_execute(VM* vm, int max_steps);

bool bc_load_file(const char* path, Bytecode* out);
bool bc_load_mem(const uint8_t* buf, size_t sz, Bytecode* out);
void bc_free(Bytecode* bc);

Host* host_create(void);
void host_destroy(Host* h);

Policy* policy_default(void);
Policy* policy_from_env(void);
void policy_destroy(Policy* p);

/* Utility */
void value_print(const Value* v);
bool value_to_bool(const Value* v, bool* out);
bool value_copy(Value* dst, const Value* src);
void value_free(Value* v);
int bcvm_get_last_error(VM* vm);

#endif /* BCVM_H */
