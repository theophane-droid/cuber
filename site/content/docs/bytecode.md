---
title: "Bytecode format & instructions"
---


## `.bc` file format

The bytecode file is a small binary container with constant pools and a code
section. Parsing logic lives in `src/bytecode.c`.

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
| n_globals | u16 | Highest global slot used + 1 |
| code_size | u32 | Code section length in bytes |

### Pools

- `n_ints` × `i64`
- `n_floats` × `f64`
- `n_strings` × (`u32 len` + `len` bytes UTF-8, NUL-terminated data)

Then the raw code section (`code_size` bytes).

### Proc-name map (version 2)

Modules written with format **version 2** end with an optional proc-name map:

| Field | Type | Description |
|---|---:|---|
| n_proc_names | u16 | Map entry count |
| entries | n × (`u16 proc_id` + `u16 str_idx`) | Proc name = `str_pool[str_idx]` |

Names live in the string pool (not a separate blob) so pool-wide policies
apply to them too. `PROCSET` attaches the mapped name to the proc table
entry; the `vm procs` introspection shows it next to the id. Version 1
modules load fine and simply report `(unnamed)`.

Each string carries a refcount for the pool itself: pushes from `PUSHS`
increment it, and module unload (`bc_free`) releases it. Strings referenced
by globals/stack stay valid after module unload.

### At-rest sealing (strings and code)

Pool strings (so also proc names) and module code sections never rest as
plaintext in process memory:

- The loader XOR-seals pool strings with a key rolled once per run
  (`_bc_str_seal`). Reads go through `_bc_str_cstr`, which decrypts on the
  fly into a small rotating scratch ring, wiped on reuse and at every
  beacon quiescent point (`SLEEP_MS`): a memory dump of an idle beacon
  shows no static strings.
- Module code carries the same policy (`_bc_code_seal`): a module is
  unsealed only while it is the one executing. Imported jobs rest sealed
  until their first `CALLP`, a caller module is resealed while a callee
  runs, and the running module is sealed across `SLEEP_MS` between two
  polls. Sealing is a symmetric XOR keystream keyed on the byte offset,
  so unsealing restores the exact image.
- Buffers that transiently held plaintext (loader staging, print render,
  freed strings/bytes) are wiped before being released (`_bc_wipe_free`),
  so nothing readable lingers in freed heap chunks.

Runtime-composed strings (concatenation results, hostcall outputs) are
short-lived heap values and stay plaintext only while in use.
`tools/check_mem_seal.py` (in the test battery) dumps a live idle
interpreter and asserts that both the string pool and the code section are
unreadable in the memory image.

## Instruction set

Numbers below are opcode bytes (from `include/bcvm_ref.h`, the single source
of truth shared with the assembler tools). `imm` sizes are operand bytes
after the opcode.

| Op | Hex | imm | Effect |
|---|---:|---:|---|
| NOP | 0x00 | 0 | no-op |
| HALT | 0x01 | 0 | stop at top level; inside a proc frame: return nil |
| PUSHI | 0x02 | 2 | push `int_pool[u16]` |
| PUSHF | 0x03 | 2 | push `float_pool[u16]` |
| PUSHS | 0x04 | 2 | push `str_pool[u16]` (increments its refcount) |
| POP | 0x05 | 0 | drop top |
| DUP | 0x06 | 0 | duplicate top |
| LOADG | 0x07 | 2 | push `globals[u16]` |
| STOREG | 0x08 | 2 | pop into `globals[u16]` |
| ADD/SUB/MUL/DIV | 0x09-0x0C | 0 | numeric; division by zero raises |
| EQ/NEQ/LT/LE/GT/GE | 0x0D-0x12 | 0 | compare (strings compare lexicographically) |
| CONCAT | 0x13 | 0 | string + string |
| TOINT / TOFLT / TOSTR | 0x14-0x16 | 0 | conversions |
| JMP | 0x17 | 4 | relative jump (i32) |
| JT / JF | 0x18/0x19 | 4 | relative jump if true / if false (pops condition) |
| HOST | 0x1A | 3 | hostcall: `u16 id`, `u8 argc` |
| GETERR | 0x1B | 0 | push last error code |
| CFG_SET/GET/DEL/HAS | 0x1C-0x1F | 0 | typed config store |
| TYPE | 0x20 | 0 | push type tag of top |
| ISTYPE | 0x21 | 0 | pop (expected,value) -> bool |
| PROCSET | 0x22 | 7 | `u16 proc id`, `u8 argc`, `u32 addr` |
| PROCDEL | 0x23 | 2 | `u16 proc id` |
| CALLP | 0x24 | 3 | `u16 proc id`, `u8 argc` |
| RET | 0x25 | 0 | return from procedure (value under args) |
| ARG | 0x26 | 1 | push `u8`-th argument of current frame |
| SWAP | 0x27 | 0 | swap top two |
| RAISE | 0x28 | 0 | raise top as error code |

### Value type tags (`TYPE`/`ISTYPE`)

| tag | type |
|---:|---|
| 0 | nil |
| 1 | int |
| 2 | float |
| 3 | string |
| 4 | bool |
| 5 | bytes |

### Error conditions

Every operand is bounds-checked. Violations raise typed `BcErr` codes
(see `errors.md`):

- code/const/global index out of bounds
- stack under/overflow
- procedure not found / bad argc / proc stack overflow
- type errors, division by zero
- failing hostcalls (unless the hostcall documents value-based error returns)
- unsupported opcode (version mismatch)
- import errors (`BCERR_BC_FORMAT`, `BCERR_PROC_IMPORT`)
- step limit exceeded

With fail-fast (default) these end the program with a diagnostic; with
`NOFL` they unwind one frame and execution continues (see
`security_policy.md`).
