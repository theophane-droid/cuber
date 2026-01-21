---
title: "Assembler guide"
---


This guide explains how to write `.bcasm` programs and assemble them to `.bc`.

## Core concepts

- The VM is **stack-based**.
- Most instructions **pop** their operands and **push** results.
- Constants (ints/floats/strings) live in constant pools.

## Assemble a program

```sh
python3 tools/bcasm.py examples/arith.bcasm -o examples/arith.bc --globals 8
```

## Labels

Labels are written as `name:` and are resolved to relative jumps.

```asm
loop:
  ; ...
  JT loop
```

## Host calls

Host calls use:

```asm
HOST <NAME_OR_ID> <argc>
```

The assembler accepts host names listed in `tools/bcasm.py` (`HOST` mapping).

See `host_api.md` for the full API.

## Procedures

BCVM supports bytecode procedures:

- `PROCSET <proc_id> <argc> <label>` registers a procedure
- `CALLP <proc_id> <argc>` calls it
- `ARG <index>` reads an argument within a procedure
- `RET` returns

This enables modular bytecode and dynamic import of procedures via `HOST PROC_IMPORT`.
