
#ifndef BYTECODE_H
#define BYTECODE_H

#include <stdint.h>

typedef enum {
    OP_NOP = 0x00,
    OP_HALT = 0x01,
    OP_PUSHI = 0x02,      /* u16 idx */
    OP_PUSHF = 0x03,      /* u16 idx */
    OP_PUSHS = 0x04,      /* u16 idx */
    OP_POP   = 0x05,
    OP_DUP   = 0x06,
    OP_LOADG = 0x07,      /* u16 idx */
    OP_STOREG= 0x08,      /* u16 idx */
    OP_ADD   = 0x09,
    OP_SUB   = 0x0A,
    OP_MUL   = 0x0B,
    OP_DIV   = 0x0C,
    OP_EQ    = 0x0D,
    OP_NEQ   = 0x0E,
    OP_LT    = 0x0F,
    OP_LE    = 0x10,
    OP_GT    = 0x11,
    OP_GE    = 0x12,
    OP_CONCAT= 0x13,
    OP_TOINT = 0x14,
    OP_TOFLT = 0x15,
    OP_TOSTR = 0x16,
    OP_JMP   = 0x17,      /* s32 rel */
    OP_JT    = 0x18,      /* s32 rel */
    OP_JF    = 0x19,      /* s32 rel */
    OP_HOST  = 0x1A,    
    OP_GETERR   = 0x1B,  /* push int (dernier code d’erreur VM) */
    OP_CFG_SET  = 0x1C,  /* pop: value:string, key:int, cat:int */
    OP_CFG_GET  = 0x1D,  /* pop: key:int, cat:int | push: string */
    OP_CFG_DEL  = 0x1E,  /* pop: key:int, cat:int */
    OP_CFG_HAS  = 0x1F,  /* pop: key:int, cat:int | push: int(0/   /* u16 host_id, u8 argc */
    OP_TYPE = 0x20
} OpCode;

#endif
