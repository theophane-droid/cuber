---
title: "Assembler (.bcasm)"
---


The `.bcasm` format is a minimal textual assembler for the BCVM bytecode.

`.cube` is the standard way to write programs (see `cube_language.md`); the
assembler mostly serves to read `-S` disassembly output and very small
hand-written probes. This guide covers the whole format; the opcode/hostcall
tables live in `bytecode.md` and `host_api.md`, and the implementation is
`tools/bcasm.py`.

## Core concepts

- The VM is **stack-based**: most instructions **pop** their operands and
  **push** results.
- Constants (ints/floats/strings) live in constant pools; the assembler
  builds them from your literals.

## Assemble a program

```sh
python3 tools/bcasm.py myprog.bcasm -o myprog.bc --globals 8
./build/cuber myprog.bc
```

`--globals N` sets the global slot count. Phase order: the assembler
performs two passes (code + fixups, then label resolution for relative
jumps).

## Comments

- Line comments: start the line with `#` or `;`
- Inline comments: `; ...` (`#` is reserved for immediate literals like
  `#42`, `#3.14`)

## Literals

- `PUSHI #42`: integer
- `PUSHF #3.14` or `PUSHF 3.14`, float
- `PUSHS "text"`: string, escapes: `\n`, `\t`, `\"`, `\\`

## Labels and jumps

Labels are written `name:` and resolved to relative jumps.

```asm
loop:
  ; ...
  JT loop
  JMP end
end:
  HALT
```

Jump operands accept both labels and signed relative byte offsets.

## Host calls

```asm
HOST <NAME_OR_ID> <argc>
```

Example:

```asm
PUSHS "hello"
HOST PRINT 1
```

`argc` values are popped in push order (`args[0]` = first pushed). Hostcall
names come from `include/bcvm_ref.h` (`BCVM_HOSTCALL_LIST`), the single
source of truth for all tools.

## Procedures

- `PROCSET <proc id> <argc> <label> [<name>]`: register a procedure; the
  optional `<name>` is stored in the module's proc-name map (default: the
  label without its `fn_` prefix) and shows up in `vm procs` and `bcdis`
- `CALLP <proc id> <argc>`: call it
- `ARG <index>`: read an argument of the current frame
- `RET`: return (the value under the argument area is the result)

A called proc returns a `(status, result)` pair to its caller; `RET` with
nothing above the args returns `(0, nil)`. `HALT` inside a procedure frame
behaves like `RET`.

Procedure ID ranges are namespaced (see `system_procs.md`); dynamic import
of modules goes through `HOST PROC_IMPORT` and is unloaded with
`HOST PROC_CLEAR`.

## Runtime arguments in procedures

Modules intended for dynamic import (`PROC_IMPORT`, `cuber --program`, the
management server) should:

- be entered at offset 0,
- end with `RET` (`HALT` in-frame also returns, so older payloads still
  work),
- keep globals slot usage below 128 (see `architecture.md`, "Global model").

## Modules vs programs

- **Program**: executed by the runner, ends with `HALT`.
- **Module**: imported as a proc (id chosen by the importer), runs from
  offset 0, must `RET` instead of `HALT`; helpers and functions inside use
  proc ids from the import namespace (3000+ for management-server jobs), globals
  in slots 0-127.
