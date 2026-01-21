---
title: "Managed Memory Layer (BYTES + MEM handles)"
---


This layer is designed to let bytecode construct and manipulate native-compatible data layouts (structs, arrays, encoded strings) **without** external libraries (no libffi).

It separates two concepts:

- **BYTES**: immutable byte buffers (safe to share, functional style).
- **MEM handles**: mutable pinned buffers with stable addresses (tracked pointers).

The intended usage is:

- Use **BYTES** to build or transform data safely.
- Convert to **MEM** when you need a stable pointer or in-place mutation.

---

## BYTES model

`BYTES` values are VM values of type `VAL_BYTES`. They are reference-counted and may be shared internally, so the host API treats them as **immutable**:

- Any operation that "modifies" a BYTES returns a **new BYTES** value.
- This prevents surprise aliasing bugs in bytecode and is friendly to higher-level languages.

### BYTES hostcalls

All offsets and lengths are in bytes. All numeric accessors use **little-endian** encoding.

- `BYTES_NEW(size:int) -> bytes`
  - Returns a zero-initialized bytes of length `size`.

- `BYTES_LEN(b:bytes) -> int`

- `BYTES_SLICE(b:bytes, off:int, len:int) -> bytes`
  - Returns a copied slice. Fails if out of range.

- `BYTES_RESIZE(b:bytes, new_len:int) -> bytes`
  - Grows with zero-fill, shrinks by truncation.

- `BYTES_FILL(b:bytes, off:int, len:int, byte:int) -> bytes`
  - Returns a new BYTES with the specified range filled.

- `BYTES_COPY(dst:bytes, dst_off:int, src:bytes, src_off:int, len:int) -> bytes`
  - Returns a new BYTES: a copy of `dst` with `len` bytes overwritten from `src`.

- `BYTES_CONCAT(a:bytes, b:bytes) -> bytes`

- `BYTES_TO_HEX(b:bytes) -> string`
  - Lowercase hex, no separators.

- `BYTES_FROM_HEX(s:string) -> bytes`
  - Accepts hex digits. Ignores spaces, newlines, `:`, `_`, `-`, and an optional `0x` prefix.

- `BYTES_GET_LE(b:bytes, off:int, width:int) -> int`
  - `width` must be 1,2,4,8.

- `BYTES_SET_LE(b:bytes, off:int, width:int, value:int) -> bytes`
  - Returns a new BYTES with the encoded integer written at `off`.

### BYTES helper hostcalls

These are convenience primitives commonly needed when building higher-level languages.

- `BYTES_EQ(a:bytes, b:bytes) -> bool`
- `BYTES_CMP(a:bytes, b:bytes) -> int` (`-1/0/1`, lexicographic)
- `BYTES_FIND(hay:bytes, needle:bytes, [start:int]) -> int` (index or `-1`)
- `BYTES_FIND_BYTE(b:bytes, byte:int, [start:int]) -> int` (index or `-1`)
- `BYTES_XOR/AND/OR(a:bytes, b:bytes) -> bytes` (requires equal lengths)
- `BYTES_PACK_LE(width:int{1,2,4,8}, value:int) -> bytes`
- `BYTES_APPEND_LE(b:bytes, width:int{1,2,4,8}, value:int) -> bytes`

---

## MEM handles model

A **MEM handle** represents a pinned block of memory allocated and tracked by the host runtime.
It is stored in a host-side table and referenced by a small integer handle ID.

Key properties:

- The underlying block address is **stable** for its lifetime.
- `MEM_SLICE` creates a view (offset+length) over the same underlying block.
- Lifetime is controlled by **scopes** (stack discipline) and an optional **persistent** flag.

This is the building block for:

- Passing pointers to native APIs (later via your dispatcher/spoofcall layer).
- Building structs containing pointers to other pinned buffers.
- Receiving output written in-place by native code.

### Scopes

The host maintains an integer `mem_scope` depth.

- `MEM_SCOPE_PUSH() -> int`
  - Increments the scope depth and returns the new depth.

- `MEM_SCOPE_POP() -> int`
  - Frees all non-persistent handles created in the current depth and returns the number freed.

Scopes are meant to match high-level constructs (function frames, temporary allocations during one syscall, etc.).

### MEM hostcalls

- `MEM_NEW(size:int) -> int(handle)`
  - Allocates a zeroed block and returns a handle.

- `MEM_PIN(b:bytes) -> int(handle)`
  - Copies BYTES into a pinned block.

- `MEM_PIN_PERSIST(b:bytes) -> int(handle)`
  - Same as `MEM_PIN` but survives `MEM_SCOPE_POP`.

- `MEM_UNPIN(handle:int) -> int`
  - Frees the handle immediately. Returns 1 if freed, 0 if invalid.

- `MEM_PTR(handle:int) -> int`
  - Returns the pointer value (`uintptr_t`) as a VM int.

- `MEM_SIZE(handle:int) -> int`
  - Size of the handle view (slice length).

- `MEM_SLICE(handle:int, off:int, len:int) -> int(handle)`
  - Creates a new handle view over the same block. Shares the underlying block with refcounting.

- `MEM_TO_BYTES(handle:int) -> bytes`
  - Copies the handle view into a BYTES.

- `MEM_READ(handle:int, off:int, len:int) -> bytes`
  - Copies a subrange of the handle view.

- `MEM_WRITE(handle:int, off:int, data:bytes) -> int(written)`
  - Writes `len(data)` bytes at offset `off` into the handle view. Fails if out of range.

### MEM bulk helpers

- `MEM_FILL(handle:int, off:int, len:int, byte:int) -> int(written)`
  - Equivalent to `memset` on a subrange.

- `MEM_COPY(dst:int, dst_off:int, src:int, src_off:int, len:int) -> int(written)`
  - `memmove` between two handles.

- `MEM_COMPARE(a:int, a_off:int, b:int, b_off:int, len:int) -> int`
  - Returns `-1/0/1` like `memcmp`.

- `MEM_FIND_BYTE(handle:int, byte:int, [start:int]) -> int`
  - Returns the first index of `byte` or `-1`.

### Typed accessors

- `MEM_GET_LE(handle:int, off:int, width:int{1,2,4,8}) -> int`
- `MEM_SET_LE(handle:int, off:int, width:int{1,2,4,8}, value:int) -> int(1)`

### Scope utilities

- `MEM_PROMOTE(handle:int) -> int(handle)`
  - Moves a non-persistent handle from the current scope into the parent scope (if possible).

---

## Encoding / casting helpers

These helpers are meant to keep bytecode small while supporting common OS ABI types.

- `STR_TO_CSTRZ(s:string) -> bytes`
  - UTF-8 bytes terminated by `\0`.

- `BYTES_CSTRZ_TO_STR(b:bytes, [off:int]) -> string`
  - Reads until NUL or end of buffer.

- `STR_TO_UTF16LEZ(s:string) -> bytes`
  - UTF-16LE with trailing `0x0000`.
  - Surrogate pairs are generated for codepoints > U+FFFF.
  - Invalid UTF-8 sequences are replaced with U+FFFD.

- `BYTES_UTF16LEZ_TO_STR(b:bytes, [off:int], [max_u16:int]) -> string`
  - Decodes until `0x0000`, `max_u16` code units, or buffer end.

Additional helpers:

- `STR_TO_UTF8_BYTES(s:string) -> bytes`
  - Raw UTF-8 bytes (no terminator).

- `BYTES_UTF8_TO_STR(b:bytes, [off:int], [len:int]) -> string`
  - Treats bytes as UTF-8 (no validation) and copies into a VM string.

---

## System helpers

- `SYS_PTR_SIZE() -> int`
  - Returns 4 or 8.

- `SYS_OS_NAME() -> string`
  - Returns `"windows"` on Windows, otherwise `"linux"`.

---

## Design constraints and safety notes

- **No arbitrary memory access**: bytecode cannot dereference arbitrary addresses. Only host-managed handles are readable/writable.
- **Stable pointers**: MEM blocks are fixed-size. There is no realloc that would invalidate `MEM_PTR` results.
- **Nested pointers**: to build a struct containing a pointer to another struct/buffer, allocate two MEM blocks and write `MEM_PTR(child)` into the parent.
- **Async API calls**: if a native API retains a pointer after returning, the bytecode must hold the handle in a persistent scope or manually manage its lifetime.

---

## Example: PROCESSENTRY32W packing

See: `examples/processentry32w_pack.bcasm`

It demonstrates:

- choosing struct size and offsets based on `SYS_PTR_SIZE()`
- writing fields with `BYTES_SET_LE`
- writing a UTF-16LEZ string into `szExeFile[MAX_PATH]`
- reading it back using `BYTES_UTF16LEZ_TO_STR`
