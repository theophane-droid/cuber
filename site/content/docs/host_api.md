---
title: "Host API"
---


Host calls are invoked from bytecode using:

```asm
HOST <ID|NAME> <argc>
```

The VM pops `argc` values from the stack. Argument order is preserved:

- If bytecode pushes `a` then `b` then calls `HOST X 2`, the host receives `args[0]=a`, `args[1]=b`.

Most host calls push **one** return value, but a few may push multiple values (documented below).

> **Note**: IDs and names are generated from `include/bcvm_ref.h`
> (`BCVM_HOSTCALL_LIST`), the single source of truth shared by the C
> dispatcher, the assembler and the CUBE compiler (via `tools/refparse.py`).

---

## Console / basic

- `PRINT (0)`: prints all arguments separated by spaces and adds `\n`.
- `STRLEN (1)`: `string -> int`.
- `SLEEP_MS (2)`: `int -> (void)`.
- `TIME_MS (3)`: `() -> int`.
- `RANDOM_INT (4)`: `(min:int, max:int) -> int`.
- `RANDOM_F01 (5)`: `() -> float`.

---

## Processes (policy: allow_process)

- `PROC_EXEC (10)`: run program, wait, return exit code.
  - Args: `prog:string, [arg:string...]`
  - Returns: `int`

- `PROC_RUN_CAPTURE (11)`: run program and capture stdout+stderr.
  - Args: `prog:string, [arg:string...]`
  - Returns: `string`

- Streaming:
  - `PROC_RUN_STREAM_OPEN (12)`: returns stream handle (int)
  - `PROC_RUN_STREAM_READ (13)`: `(handle:int) -> string|bytes|nil`
  - `PROC_RUN_STREAM_CLOSE (14)`: `(handle:int) -> exit_code:int`

---

## Networking (policy: allow_network)

- `NET_CONNECT (20)`: `(host:string, port:string) -> socket:int`
- `NET_SEND (21)`: `(socket:int, data:string|bytes) -> sent:int`
- `NET_RECV (22)`: `(socket:int, max_bytes:int) -> bytes`
- `NET_CLOSE (23)`: `(socket:int) -> (void)`
- `NET_LISTEN (24)`: `(host:string, port:string) -> listener:int`
- `NET_ACCEPT (25)`: `(listener:int) -> socket:int`

Non-raising variants (used by supervision loops such as the management agent):

- `NET_CONNECT_TRY (120)`: `(host:string, port:string) -> socket:int`, `-1` on failure (never raises)
- `NET_SEND_TRY (121)`: `(socket:int, data:string|bytes) -> sent:int`, `-1` on failure (never raises)
- `NET_RECV_TRY (122)`: `(socket:int, max_bytes:int) -> string`, `""` on failure or no data (never raises)

If `restrict_loopback_only` is enabled in policy, only `127.0.0.1`/`::1` are allowed.

---

## String helpers

- `STR_FIND (30)`: `(hay:string, needle:string[, from:int]) -> index:int (-1 if not found)`
  - `from` is an optional byte offset (clamped to the string; out-of-range returns -1).
- `STR_REPLACE (31)`: `(s:string, needle:string, repl:string) -> string`
- `RE_MATCH (32)`: `(s:string, regex:string) -> bool` (POSIX; may be unavailable on Windows builds)
- `RE_REPLACE (33)`: `(s:string, regex:string, repl:string) -> string`
- `STR_CONTAINS (34)`: `(s:string, sub:string) -> bool`
- `STR_STARTSWITH (35)`: `(s:string, prefix:string) -> bool`
- `STR_ENDSWITH (36)`: `(s:string, suffix:string) -> bool`
- `STR_BETWEEN (37)`: `(s:string, left:string, right:string) -> string|nil`

---

## Filesystem (policy: allow_fs)

- `FILE_READ (40)`: `(path:string) -> bytes` (size limited)
- `FILE_WRITE (41)`: `(path:string, data:string|bytes) -> int(written)`
- `FILE_CREATE (42)`: `(path:string) -> bool`
- `FILE_EXISTS (43)`: `(path:string) -> bool`
- `FILE_STAT (44)`: `(path:string) -> string(JSON)`
- `DISK_INFO (45)`: `() -> string(JSON)`


- `SYS_PLATFORM (46)`: `() -> string` (`"linux"` or `"windows"`)
- `CWD (47)`: `() -> string` (current working directory)
- `CHDIR (48)`: `(path:string) -> bool`
- `DIR_LIST (49)`: `([path:string]) -> string` (newline-separated entry names)

### Job / module arguments

These are **positional arguments** provided either by the management server
(`runbc`/`bgbc` with the `JOB` line) or by the `cuber` runner (any arguments
after the bytecode path on the command line).

- `ARGC (52)`: `() -> int`
- `ARGV (53)`: `(i:int) -> string` (empty string if out of range)
- `ARGV_INT (54)`: `(i:int, default:int) -> int` (base-10 parse or default)
- `ARGS_SET_HEX (55)`: `(argc:int, joined_hex:string) -> bool`
  - Internal: sets args from a whitespace-separated list of hex-encoded UTF-8 tokens.

If `fs_root` is set, paths are restricted to that subtree.

---

## HTTP / WebSocket (policy: allow_network)

- `HTTP_REQUEST (50)`: performs an HTTP/HTTPS request (libcurl backend,
  or the native WinHTTP backend on Windows builds without libcurl).
  - Args: `method:string, url:string, [body:string|bytes|nil], [headers:string]`
  - Returns: pushes `status:int` then `body:bytes` (body is on top of the stack)
  - `headers` is newline-separated, e.g. `"Accept: */*\nX-Test: 1\n"`
  - If policy `allow_insecure_tls` is enabled, TLS verification can be disabled.

- `WS_CONNECT (60)`: `(url:string) -> ws:int`
- `WS_SEND (61)`: `(ws:int, data:string|bytes) -> int(sent)`
- `WS_RECV (62)`: `(ws:int, max_bytes:int) -> string|bytes|nil`
- `WS_CLOSE (63)`: `(ws:int) -> (void)`

---

## Dynamic procedure import

- `PROC_IMPORT (51)`: imports bytecode from bytes/string into a procedure slot.
  - Args: `proc_id:int, argc:int, payload:bytes|string`
  - Returns: pushes `err:int` (0 on success)
- `PROC_CLEAR (56)`: `(min_proc_id:int, max_proc_id:int) -> removed:int`
  - Deletes all registered procedures with proc id in `[min, max]` and frees the
    bytecodes owned by them. Long-running hosts (the management agent) use it
    to unload job modules; see `system_procs.md` for the standard ranges.

---

## BYTES (immutable buffers)

All numeric accessors use **little-endian** encoding.

Core:

- `BYTES_NEW (70)`: `(size:int) -> bytes`
- `BYTES_LEN (71)`: `(b:bytes) -> int`
- `BYTES_SLICE (72)`: `(b:bytes, off:int, len:int) -> bytes` (copy)
- `BYTES_RESIZE (73)`: `(b:bytes, new_len:int) -> bytes`
- `BYTES_FILL (74)`: `(b:bytes, off:int, len:int, byte:int) -> bytes`
- `BYTES_COPY (75)`: `(dst:bytes, dst_off:int, src:bytes, src_off:int, len:int) -> bytes`
- `BYTES_CONCAT (76)`: `(a:bytes, b:bytes) -> bytes`
- `BYTES_TO_HEX (77)`: `(b:bytes) -> string`
- `BYTES_FROM_HEX (78)`: `(s:string) -> bytes`
- `BYTES_GET_LE (79)`: `(b:bytes, off:int, width:int{1,2,4,8}) -> int`
- `BYTES_SET_LE (80)`: `(b:bytes, off:int, width:int{1,2,4,8}, value:int) -> bytes`

Helpers:

- `BYTES_EQ (102)`: `(a:bytes, b:bytes) -> bool`
- `BYTES_CMP (103)`: `(a:bytes, b:bytes) -> int(-1|0|1)` lexicographic
- `BYTES_FIND (104)`: `(hay:bytes, needle:bytes, [start:int]) -> int(index|-1)`
- `BYTES_FIND_BYTE (105)`: `(b:bytes, byte:int, [start:int]) -> int(index|-1)`
- `BYTES_XOR (106)`: `(a:bytes, b:bytes) -> bytes` (same length)
- `BYTES_AND (107)`: `(a:bytes, b:bytes) -> bytes` (same length)
- `BYTES_OR (108)`: `(a:bytes, b:bytes) -> bytes` (same length)
- `BYTES_PACK_LE (109)`: `(width:int{1,2,4,8}, value:int) -> bytes`
- `BYTES_APPEND_LE (110)`: `(b:bytes, width:int{1,2,4,8}, value:int) -> bytes`

---

## MEM (pinned, mutable memory handles)

MEM handles are integers managed by the host runtime. They provide stable addresses and in-place mutation.

Scopes:

- `MEM_SCOPE_PUSH (81)`: `() -> depth:int`
- `MEM_SCOPE_POP (82)`: `() -> freed:int`

Allocation / lifetime:

- `MEM_NEW (83)`: `(size:int) -> handle:int`
- `MEM_PIN (84)`: `(b:bytes) -> handle:int` (copy into pinned memory)
- `MEM_PIN_PERSIST (85)`: `(b:bytes) -> handle:int` (survives scope pop)
- `MEM_UNPIN (86)`: `(handle:int) -> int(0|1)`
- `MEM_PROMOTE (95)`: `(handle:int) -> handle:int` (move handle to parent scope)

Access:

- `MEM_PTR (87)`: `(handle:int) -> int(pointer)`
- `MEM_SIZE (88)`: `(handle:int) -> int`
- `MEM_SLICE (89)`: `(handle:int, off:int, len:int) -> handle:int` (view)
- `MEM_TO_BYTES (90)`: `(handle:int) -> bytes` (copy)
- `MEM_READ (91)`: `(handle:int, off:int, len:int) -> bytes` (copy)
- `MEM_WRITE (92)`: `(handle:int, off:int, data:bytes) -> int(written)`
- `MEM_GET_LE (93)`: `(handle:int, off:int, width:int{1,2,4,8}) -> int`
- `MEM_SET_LE (94)`: `(handle:int, off:int, width:int{1,2,4,8}, value:int) -> int(1)`

Bulk helpers:

- `MEM_FILL (111)`: `(handle:int, off:int, len:int, byte:int) -> int(written)`
- `MEM_COPY (112)`: `(dst:int, dst_off:int, src:int, src_off:int, len:int) -> int(written)`
- `MEM_COMPARE (113)`: `(a:int, a_off:int, b:int, b_off:int, len:int) -> int(-1|0|1)`
- `MEM_FIND_BYTE (114)`: `(handle:int, byte:int, [start:int]) -> int(index|-1)`

---

## Encoding / casting helpers

- `STR_TO_CSTRZ (96)`: `(s:string) -> bytes` (UTF-8 + NUL)
- `BYTES_CSTRZ_TO_STR (97)`: `(b:bytes, [off:int]) -> string`
- `STR_TO_UTF16LEZ (98)`: `(s:string) -> bytes` (UTF-16LE + NUL)
- `BYTES_UTF16LEZ_TO_STR (99)`: `(b:bytes, [off:int], [max_u16:int]) -> string`

Extra:

- `STR_TO_UTF8_BYTES (115)`: `(s:string) -> bytes` (raw UTF-8, no NUL)
- `BYTES_UTF8_TO_STR (116)`: `(b:bytes, [off:int], [len:int]) -> string` (treat bytes as UTF-8)

---

## System helpers

- `SYS_PTR_SIZE (100)`: `() -> int` (4 or 8)
- `SYS_OS_NAME (101)`: `() -> string` (`"windows"` or `"linux"`)

---

## Dynamic FFI (policy: allow_ffi)

This is a **minimal**, dependency-free FFI meant for **benign plugin/scripting**.

Runtime gate:

- FFI is disabled by default.
- FFI is enabled by default; it can be disabled with `BCVM_ALLOW_FFI=0` in the environment, or re-enabled at runtime with
  `CFG_SET("POLY","FFI",1)`.

**Every native call runs under the fault guard** (`sys_ffi_call_guarded()`):
a faulting call (bad signature, bad pointer) does not kill the process:
`FFI_CALL` returns `nil` and `FFI_LAST_ERR` reports `6`. See `errors.md`.

Limitations by design:
- integer/pointer arguments only
- no floats
- no structs-by-value
- no varargs
- no callbacks

### FFI_IMPORT (130)

Resolve a function symbol from a dynamic library.

Args:
- `lib:string` (e.g. `"libc.so.6"` on Linux, `"user32.dll"` on Windows)
- `sym:string` (symbol name)

Returns:
- `fn_handle:int` (used with `FFI_CALL`)

### FFI_CALL (131)

Call a resolved function.

Args:
- `fn_handle:int`
- `arg0..argN`: `int|bool|nil|bytes`
  - `int/bool/nil` are passed as `u64`
  - `bytes` is passed as a pointer to the underlying bytes buffer (`bytes.data`)

Returns:
- `ret:int` (u64 returned as `VAL_INT`)

### FFI error codes (FFI_LAST_ERR, 132)

- `0`: ok
- `1`: generic fallback (resolution failure with no OS error)
- `2`: library table full (64 libs max)
- `3`: invalid library index
- `4`: symbol table full (256 symbols max)
- `5`: FFI unsupported on this build (32-bit)
- `6`: **native fault**: the call raised SIGSEGV/SIGBUS/SIGFPE/SIGILL (or a
  Windows structured exception) and was recovered by the guard. The VM
  survived; `FFI_CALL` returned `nil`.

Other values are the live OS error:
- Linux: `errno`
- Windows: `GetLastError()`

### FFI_CLEAR_ERR (133)

Clears the stored error and resets `errno` / `SetLastError(0)`.

### FFI_CLOSE_LIB (134)

Closes a loaded library by name and invalidates all cached symbols for it.

Returns:
- `1` if the library was found and closed
- `0` otherwise

## FFI dispatch hooks

### HOOK_INSTALL (144)

`(ffi_symbol_handle: int, proc_id: int) -> hook_id: int` (or nil on error)

Redirects all `ffi.call`s to that symbol from this VM into a bytecode proc,
at runtime, from any payload - no LD_PRELOAD, no binary patching. The hook
proc receives the original call arguments and its integer return value
becomes the `ffi.call` result, so the payload can rewrite results, deny,
log, or chain to the real function.

The original native symbol stays reachable through a `__orig.<name>`
alias registered in the same library (resolved through the normal
ffi.import path). Calling it from the hook proc chains to the untouched
native function - the classic patterns:

- hook `Sleep`/`usleep` \(>\) proc encrypts own memory, chains to the
  original, restores on wake (sleep obfuscation, Ekko-style)
- hook `CreateRemoteThread` \(>\) proc logs and returns 0 (deny-and-log)
- hook anything \(>\) rewrite arguments or results, pure bytecode

Rules:
- a symbol can hold only one hook; installing twice fails (nil)
- the proc id must exist at install time; its arity must match the number of
  `ffi.call` arguments, otherwise the call falls through to the native
  function (soft-fail, never a VM error)
- reentrancy is guarded: a ffi.call to the hooked symbol issued from inside
  the hook proc itself goes straight to the native original
- hooks installed on a library are dropped when that library is closed

### HOOK_REMOVE (145)

`(hook_id: int) -> 1|0`

Removes a dispatch hook. Returns 1 if a hook was removed, else 0. The
`__orig.<name>` alias stays (it still points at the real function and is
harmless).

## VM introspection

### VM_INTROSPECT (143)

`(what: int) -> string`

Returns a human-readable live snapshot of the VM's own state (one string,
capped at 64 KB - sections simple enough to parse or just eyeball from the
console). No system command is spawned; the engine reads its own tables.
Used by the `vm` builtin and the `vm` console command.

| `what` | Category    | Report contents |
|--------|-------------|-----------------|
| `0`    | stat        | three labeled lines: `vm: stack=sp/max frames=fp/max procs=used/max tombstones=n` `vm: mem_handles=n mem_bytes=n mem_scope=n sockets=n/max` `vm: ffi_symbols=n/256 hooks=n config_entries=n last_error=code` |
| `1`    | procs       | one line per proc: `proc <id> argc=<n> name=<name|`(unnamed)`> addr=<offset>`` plus ` module`/` imported` flags |
| `2`    | memory      | one line per MEM handle: `mem <id> len=<n> scope=<n>` (+ ` persistent`) |
| `3`    | sockets     | one line per open socket: `sock <id> <fd>` |
| `4`    | config      | one line per config key: `<fourcc>.<cat>.<fourcc>.<key>` + type / len / int value |
| `5`    | globals     | one line per non-nil global: `global <slot> <type> preview` (24-char preview) |
| `6`    | ffi         | one line per resolved symbol: `<lib>:<symbol>` |
| `7`    | hooks       | one line per installed dispatch hook: `hook <id> <lib>:<sym> -> proc <id> depth=<n>` |

Any other value returns `nil`. An empty category reports an empty string.
Purple-team use: check a beacon that has been up for days for leaked handles
or stranded globals after an exercise, verify a C2 profile actually applied,
or see which FFI symbols a job resolved - all without a second payload.
