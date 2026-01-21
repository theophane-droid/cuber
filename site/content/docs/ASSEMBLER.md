---
title: "BCVM Assembler (.bcasm)"
---


The `.bcasm` format is a minimal textual assembler for the BCVM bytecode.

## Comments

- Line comments: start a line with `#` or `;`
- Inline comments: `; ...` (the `#` character is reserved for immediates like `#42` and `#3.14`)

## Literals

- `PUSHI #42` — integer
- `PUSHF #3.14` or `PUSHF 3.14` — float
- `PUSHS "text"` — string (escapes: `\n`, `\t`, `\"`, `\\`)

## Labels & jumps

```asm
start:
  PUSHI #1
  JT end
  JF start
end:
  HALT
```

## Host calls

Host calls use the generic instruction:

```asm
HOST <NAME_OR_ID> <argc>
```

Example:

```asm
PUSHS "hello"
HOST PRINT 1
```

See `host_api.md` for the full list.
