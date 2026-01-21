---
title: "Bytecode format & instructions"
---


## `.bc` file format

The bytecode file is a small binary container with constant pools and a code section.
Parsing logic lives in `src/bytecode.c`.

### Header

All integers are **little-endian**.

| Field | Type | Description |
|---|---:|---|
| magic | u32 | `BCVM_MAGIC` (ASCII `BCVM`) |
| version | u8 | File version |
| flags | u8 | Reserved |
| n_ints | u16 | Integer constant count |
| n_floats | u16 | Float constant count |
| n_strings | u16 | String constant count |
| n_globals | u16 | Number of global slots |
| code_size | u32 | Code section length in bytes |

### Pools

- `n_ints` × `i64`
- `n_floats` × `f64`
- `n_strings` × (`u32 len` + `len` bytes)

Then the raw code section (`code_size` bytes).

## Instructions

The opcode list lives in `include/bytecode.h` and must match the assembler (`tools/bcasm.py`).

Key groups:

- **Stack ops**: `PUSHI/PUSHF/PUSHS`, `POP`, `DUP`, `SWAP`
- **Arithmetic / compare**: `ADD/SUB/MUL/DIV`, `EQ/NEQ/LT/LE/GT/GE`
- **Conversions**: `TOINT`, `TOFLT`, `TOSTR`, `TYPE`, `ISTYPE`
- **Control flow**: `JMP`, `JT`, `JF`
- **Host calls**: `HOST <id:u16> <argc:u8>`
- **Config kv**: `CFG_SET/GET/DEL/HAS`
- **Procedures**: `PROCSET/PROCDEL/CALLP/ARG/RET`

See `assembler_guide.md` and the `examples/` folder for concrete usage.
