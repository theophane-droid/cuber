---
title: "MBC1 — a tiny Python-subset language that compiles to BCVM"
---


MBC1 is a **restricted subset of Python** that compiles to BCVM bytecode (`.bc`).

The parser is CPython's own `ast` module, so your source must be valid Python syntax,
but only a small set of constructs is allowed.

This is a **V1 compiler**: it targets the current VM opcode set and does not require
any VM changes.

## Quick start

Compile:

```bash
python3 tools/mbc1.py examples/lang_v1_hello.mbc1 -o examples/lang_v1_hello.bc -S
```

Run:

```bash
./build/mbc examples/lang_v1_hello.bc
```

`-S` also writes a `.bcasm` next to the output for debugging.

## Language model (V1)

### Globals only (no locals)

In V1, **all variables are globals**. Function parameters are accessible via `ARG`,
but any assignment creates/updates a global slot.

Implications:

- A variable assigned inside a function is visible globally.
- You cannot assign to a parameter name.
- Recursion works, but using globals for temporary values can cause interference.

V2 will add locals (`LOADL/STOREL`).

### Functions

```python
def add(a, b):
    return a + b
```

Calls to user functions raise on error. BCVM `CALLP` returns `(status, result)`;
MBC1 checks `status` and emits `RAISE` if it is non-zero.

If a function `main()` exists, the compiler automatically calls it after top-level
statements.

## Supported statements

- `x = expr` (single target)
- `expr` (expression statement)
- `if cond: ... else: ...`
- `while cond: ...`
- `return` / `return expr`
- `pass`

## Supported expressions

- literals: `int`, `float`, `str`, `True/False` *(booleans are compiled as 0/1 in V1)*
- names
- binary ops: `+ - * /`
- unary minus: `-x`
- comparisons: `== != < <= > >=` *(no chained comparisons)*
- calls: `f(...)` where `f` is either a user function or a builtin

## Builtins

### `print(*args)`

Compiles to `HOST PRINT <argc>`.

### `host(name, *args)`

Calls any host function by name at compile time.

Example:

```python
def main():
    # TIME_MS takes 0 args and pushes current time in ms
    t = host("TIME_MS")
    print("t=", t)
```

Rules:
- `name` must be a **string literal**
- keyword arguments are not supported

## Known limitations (V1)

- No `None` literal (no `PUSH_NIL` opcode yet).
- No local variables.
- No keyword args, no `*args/**kwargs`.
- Only simple calls: `name(...)`.
- No `and/or/not` (yet).

## Roadmap to V2

- Add locals (`LOADL/STOREL`) + per-function local count.
- Add `PUSH_NIL` and `PUSHB` or equivalent.
- Add `and/or/not`, `break/continue`.
- Add a small standard library in bytecode.
