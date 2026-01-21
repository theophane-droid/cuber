#ifndef BYTECODE_H
#define BYTECODE_H

#include <stdint.h>
#include "bcvm_ref.h"

/* OpCodes — generated from bcvm_ref.h (single source of truth) */
typedef enum {
#define X(name, value, imm_bytes) OP_##name = (value),
    BCVM_OPCODE_LIST(X)
#undef X
} OpCode;

#endif /* BYTECODE_H */
