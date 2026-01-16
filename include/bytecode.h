#ifndef BYTECODE_H
#define BYTECODE_H

#include <stdint.h>

/* OpCodes — must match tools/bcasm.py */
typedef enum {
    OP_NOP    = 0x00,
    OP_HALT   = 0x01,

    OP_PUSHI  = 0x02, /* u16 const idx (int pool) */
    OP_PUSHF  = 0x03, /* u16 const idx (float pool) */
    OP_PUSHS  = 0x04, /* u16 const idx (string pool) */

    OP_POP    = 0x05,
    OP_DUP    = 0x06,

    OP_LOADG  = 0x07, /* u16 global idx */
    OP_STOREG = 0x08, /* u16 global idx */

    OP_ADD    = 0x09,
    OP_SUB    = 0x0A,
    OP_MUL    = 0x0B,
    OP_DIV    = 0x0C,

    OP_EQ     = 0x0D,
    OP_NEQ    = 0x0E,
    OP_LT     = 0x0F,
    OP_LE     = 0x10,
    OP_GT     = 0x11,
    OP_GE     = 0x12,

    OP_CONCAT = 0x13,
    OP_TOINT  = 0x14,
    OP_TOFLT  = 0x15,
    OP_TOSTR  = 0x16,

    OP_JMP    = 0x17, /* s32 rel */
    OP_JT     = 0x18, /* s32 rel */
    OP_JF     = 0x19, /* s32 rel */

    OP_HOST   = 0x1A, /* u16 host_id, u8 argc */
    OP_GETERR = 0x1B, /* push: int last_error */

    OP_CFG_SET = 0x1C, /* pop: value:any, key:int, cat:int */
    OP_CFG_GET = 0x1D, /* pop: key:int, cat:int | push: value:any */
    OP_CFG_DEL = 0x1E, /* pop: key:int, cat:int */
    OP_CFG_HAS = 0x1F, /* pop: key:int, cat:int | push: bool */

    OP_TYPE   = 0x20, /* pop: value:any | push: int type_code */
    OP_ISTYPE = 0x21, /* pop: expected_type:int, value:any | push: bool */

    /* --- Procedures (dynamic, by id) --- */
    OP_PROCSET = 0x22, /* u16 proc_id, u8 argc, u32 addr (abs offset in code) */
    OP_PROCDEL = 0x23, /* u16 proc_id */
    OP_CALLP   = 0x24, /* u16 proc_id, u8 argc | push: status:int, result:any */
    OP_RET     = 0x25, /* return from procedure (optionally returns top value, else nil) */
    OP_ARG     = 0x26, /* u8 idx (0-based): push argument copy */

    OP_SWAP    = 0x27, /* swap top 2 values */

    OP_RAISE   = 0x28  /* pop: code:int | raise error (unwind if in proc) */
} OpCode;

#endif /* BYTECODE_H */
