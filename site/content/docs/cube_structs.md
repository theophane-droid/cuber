---
title: "CUBE Structs, Pointers, and Endianness"
---


CUBE provides a **compile-time** `struct(...)` directive that lets you describe
native-compatible memory layouts and interact with them ergonomically.

This feature does **not** require any VM changes: it compiles down to the
existing `mem.*` hostcalls (and a small set of internal helper procedures for
big-endian conversion).

## Defining a struct

Use a top-level expression statement:

```python
struct("""
POINT le pack=4:
  x u32
  y u32
""")
```

Syntax:

```
NAME [le|be] [pack=0|1|2|4|8|16]:
  field_name type
  ...
```

Notes:
- `le` is the default endianness for scalar numeric fields.
- `pack=0` (default) means “natural alignment”.
- Comments starting with `#` are ignored.

### Types

Scalar types:

- `u8 u16 u32 u64`
- `i8 i16 i32 i64`
- `f32 f64`
- `ptr` (size = compiler `--ptr-size`)

Arrays:

- `u8[16]`, `u16[260]`, `ptr[4]`, `POINT[2]`, etc.

Endianness overrides (scalar only):

- `u32be`, `u16le` (or `u32_be`, `u16_le`)

## Generated API

Assuming a struct named `POINT`, the compiler recognizes the following calls:

### Meta

- `POINT.size()` → integer size in bytes
- `POINT.align()` → integer alignment
- `POINT.new()` → allocate a MEM handle of `POINT.size()` via `mem.new()`
- `POINT.zero(h)` → zero-fill the struct memory via `mem.fill()`

### Field offsets and pointers

- `POINT.off_x()` → byte offset of field `x`
- `POINT.addr_x(h)` → pointer (integer) to field `x` (`mem.ptr(h) + off_x`)

### Field views

- `POINT.view_x(h)` → a MEM slice handle covering the field bytes

Useful for arrays (e.g. `WCHAR[260]`) or nested structs.

### Field accessors

- `POINT.x(h)` → read scalar field value
- `POINT.x(h, v)` → write scalar field value

For **arrays** or **nested structs**, `POINT.field(h)` returns a MEM slice handle
and `POINT.field(h, bytes_value)` compiles to `mem.write(h, off, bytes_value)`.

## Pointers helper module

These are compile-time conveniences:

- `ptr.null()` → `0`
- `ptr.add(p, off)` → `p + off`
- `ptr.from_mem(h)` → `mem.ptr(h)`
- `ptr.of(h, off)` → `mem.ptr(h) + off`

## Big endian helpers

The VM only provides `*_get_le` / `*_set_le`. CUBE adds:

- `bytes.get_be(b, off, width)`
- `bytes.set_be(b, off, width, val)`
- `mem.get_be(h, off, width)`
- `mem.set_be(h, off, width, val)`

Implemented as internal procedures using `BYTES_GET_LE` / `BYTES_SET_LE`.

Note: **bytes are immutable** at the VM level, so `bytes.set_be(...)` returns a new bytes value.
Write `b = bytes.set_be(b, ...)` (same pattern as `bytes.set_le`).

## Example: calling a native API with an out-struct

The core pattern is:

1) allocate a MEM buffer using `STRUCT.new()`
2) pass `STRUCT.addr_field(h)` pointers to `ffi.call(...)`
3) read back fields via `STRUCT.field(h)`

See `examples/lang_v1_structs_smoke.cube` and `examples/lang_v1_endian_be.cube`.
