---
title: "Native-FFI: calling system APIs from CUBE"
---


Goal: call Windows/Linux system APIs simply, from C signatures (Microsoft
docs / man pages), **without modifying the VM**.

Implementation: `tools/cube_lang.py` runs a source-to-source **preprocessor**
before `ast.parse`. The core lives in `tools/cubelib/nativeffi.py` (a
rule-driven design), and directives expand into ordinary CUBE functions
that use only:

- `ffi.import_` / `ffi.call` / `ffi.last_err`
- `mem.*` (allocation, pointers, reads/writes)
- `enc.*` (CSTRZ / UTF16LEZ conversions)

Every `ffi.call` executes under the VM's **native fault guard**: a wrong
signature or a bad pointer returns `nil` (never a process crash) and
`FFI_LAST_ERR` reports `6`. See `errors.md`.

## Low-level surface

The `ffi.*` pseudo-module is a thin mapping over the hostcalls:

- `ffi.import_("libc.so.6", "getpid")` -> function handle
- `ffi.call(handle, *args)` -> int result (u64) or nil when the call faulted
  - `int/bool/nil` arguments pass as u64; `bytes` pass as a pointer to the
    buffer data (strings must be converted with `enc.*` first)
- `ffi.last_err()` -> error code (6 = native fault; other codes are
  library/symbol errors or the raw OS error)
- `ffi.clear_err()`, `ffi.close_lib(name)`

Restrictions by design: integer/pointer arguments only, no floats, no
structs-by-value, no varargs, no callbacks, 64-bit builds only.

## Preprocessor directives

### `lib("...")`

Selects the library used by subsequent `extern(...)` directives:
`lib("kernel32.dll")`, `lib("libc.so.6")`, ...

### `abi("auto"|"win64"|"posix64")`

Chooses calling-convention defaults. `auto` heuristically picks `win64` for
`.dll` else `posix64`.

### `typedef("NAME", "ALIAS")`

Adds or overrides a compile-time alias, e.g. `typedef("LPDWORD", "DWORD*")`.

### `extern("<signature>", [mode], [bufsize])`

Generates a wrapper function from a C signature. **The default mode is
`"raw"`** - what you paste is what you call; the ergonomic `"auto"` mode is
opt-in per declaration:

- `mode="raw"` (default): minimal wrapper; you pass every argument in
  exact order and it forwards to `ffi.call` (str arguments on
  `const char*`/`const wchar*` positions are converted automatically;
  ints/nil pass through as-is, so `NULL` works, e.g.
  `LookupAccountSidA(0, ...)`).
- `mode="auto"`: the compiler synthesizes an ergonomic wrapper for a few
  known patterns; when none matches, the contract line tells you the
  effective wrapper is `raw` (see "Reading the contract" below).
- `bufsize`: default buffer size used by auto wrappers.

## Auto mode patterns

1. **Windows OUT-string** (signature ending `LPWSTR, LPDWORD`):

   ```python
   lib("kernel32.dll")
   extern("BOOL WINAPI GetComputerNameW(LPWSTR lpBuffer, LPDWORD nSize)", "auto")

   def main():
       config.set("POLY", "FFI", 1)
       name = GetComputerNameW()   # zero user arguments
       print("name=", name)
   ```

   The auto wrapper allocates a UTF-16 buffer and a DWORD size handle,
   calls the API through `mem.ptr`, and returns the decoded string.

2. **POSIX `getcwd`** (`char* buf, size_t size`): allocates `bufsize` bytes
   and returns the string.

3. **Windows size-query-then-alloc** (e.g. `GetTokenInformation`): returns
   `bytes`.

4. **`ReadProcessMemory`**: returns `bytes`.

5. Fallback: a `raw` wrapper with in-string conversion only.

## Reading the contract of a generated wrapper

You never need to know the auto-mode rules by heart: **the compiler prints
the exact call surface of every `extern()`** at compile time — which pattern
matched (or `raw`), the user-supplied parameters and the return behavior:

```
$ python3 tools/cube_lang.py win_demo.cube
[ffi] BOOL WINAPI QueryFullProcessImageNameW(HANDLE hProcess, DWORD dwFlags, LPWSTR lpExeName, LPDWORD lpdwSize)
    -> QueryFullProcessImageNameW(hProcess, dwFlags) -> str ('' on failure); OUT-string decoded from a 260-wchar buffer
[ffi] HANDLE WINAPI OpenProcess(DWORD dwDesiredAccess, BOOL bInheritHandle, DWORD dwProcessId)
    -> raw: OpenProcess(dwDesiredAccess, bInheritHandle, dwProcessId) -> int (native u64); every argument is passed as-is, ...
```

Key to read the lines:

- arguments **absent from the generated call** (here the buffer and its size)
  were consumed by the pattern: they are allocated and freed for you
- `-> str` / `-> bytes` wrappers return the decoded content, `''`
  or empty bytes on failure; `-> int` (raw) returns the native u64
- for `raw` wrappers, follow the C signature exactly and pass pointers
  yourself with `mem.ptr(handle)`.

For the full generated source (the actual wrapper function bodies), add
`--emit-preproc`: it writes `<out>.preproc.cube`, the CUBE source after
preprocessing, right next to the output.

```
python3 tools/cube_lang.py example.cube --emit-preproc
```

## Structs, pointers and HANDLEs

The VM values are `int`, `float`, `str`, `bytes` and memory handles
(`mem.*`, `struct(...)`):

- **Struct as input**: declare it with `struct(...)`, create a handle with
  `S.new()`, pass `mem.ptr(handle)` to the FFI call (or use `raw` mode).
- **Struct as output**: allocate (`S.new()`), pass `mem.ptr(...)`, then read
  fields via the struct accessor functions.
- **HANDLE**: pass the integer as-is (opaque pointer). Auto rules never
  touch HANDLE arguments.

`cube_structs.md` covers the compile-time struct declarations, and
`memory_layer.md` the backing MEM layer.

## Example pack

`examples/nativeffi_pack/` contains executable and executable-ready demos:

| file | demonstrates |
|---|---|
| `linux_getcwd_auto.cube` | `extern("char* getcwd(char* buf, size_t size)")` in auto mode, returns `str` |
| `linux_readlink_self_exe.cube` | raw `readlink` (no NUL on purpose), decoded via `enc.utf8_to_str` |
| `linux_ffi_fault_guard.cube` | **survives a deliberate fault** (bad pointer to `strlen`), errors reported via `FFI_LAST_ERR == 6` |
| `pointers_demo.cube` | `T*` / `T**` with `mem.new` + `mem.ptr` + `mem.get_le/set_le` |
| `windows_process_image_name.cube` | raw `OpenProcess`, auto `QueryFullProcessImageNameW` (OUT WSTR + size) |
| `windows_token_info_blob.cube` | raw `GetTokenInformation` (explicit two-pass size query), minimal `TOKEN_ELEVATION` parsing |
| `windows_token_rich.cube` | full token recon: identity via `LookupAccountSidA`, UAC elevation type, session id, origin LUID, `TOKEN_STATISTICS` (token/auth/modified LUIDs) and the privilege list with names via `LookupPrivilegeNameA` |
| `windows_createfile_readonly.cube` | raw `CreateFileW` with automatic LPCWSTR conversion for `str` arguments |
| `windows_edr_bindings_only.cube` | bindings only (no usage): VirtualAllocEx, WriteProcessMemory, CreateRemoteThread, NtMapViewOfSection |
| `windows_ffi_fault_guard.cube` | Windows equivalent of the fault-guard demo (lstrlenA with a bad pointer) |

The Linux demos run in CI (`tools/test_nativeffi_pack.sh`); the Windows
demos run unmodified on Windows or under Wine (fault guard included).

## Quick pointer patterns

`u32*` out-parameter:

```python
out = mem.new(4)
mem.set_le(out, 0, 4, 0)
SomeApi(mem.ptr(out))
val = mem.get_le(out, 0, 4)
```

`T**` (pointer to a pointer):

```python
slot = mem.new(sys.ptr_size())
mem.set_le(slot, 0, sys.ptr_size(), 0)
SomeApiThatWritesPointer(mem.ptr(slot))
p = mem.get_le(slot, 0, sys.ptr_size())
```

Built-in-memory output buffers are also frequently packed with
`struct("...")` multi-line declarations; see `cube_structs.md`.

## Indirect calls (COM vtables, function-pointer tables)

Two primitives address a **raw native function address** read out of a
vtable (`this->lpVtbl->Method`) — the FFI normally only resolves *named*
symbols:

- **`ffi.set_addr(handle, addr)`** retargets an already-imported symbol entry
  to call `addr`. **Handle with care**: the FFI symbol table is shared by
  every module/job running in the same agent process, and the retarget
  **persists** — a module that borrows e.g. `GetCurrentProcessId` as its
  sacrificial handle "poisons" that name: the next job resolving the same
  lib+name reuses the poisoned entry and faults (observed live: a job calling
  the real `GetCurrentProcessId` after an earlier `wmi_exec` run returned nil
  with `ffi_last_err=6`). Borrow a symbol that no module ever calls for
  real, or better use `call_addr` below.
- **`ffi.call_addr(addr, args...)` (hostcall 136)** calls a raw address
  **without any symbol-table entry** — nothing to poison. Same argument
  marshalling and fault guard as `ffi.call`; `addr=0` returns nil with
  `ffi_last_err=6`. Validation: `examples/lang_v2_ffi_call_addr.cube`
  (dlsym(getpid) -> call_addr -> pid) and the WMI chain (`lat/wmi_exec.cube`).

Vtable derefs are done with an `RtlMoveMemory` trampoline (the FFI never
dereferences a raw pointer by itself):

```python
def deref8(p):                       # read 8 bytes at a native address
    tmp = mem.new(8)
    RtlMoveMemory(mem.ptr(tmp), p, 8)
    return mem.get_le(tmp, 0, 8)

vt = deref8(this)
method = deref8(vt + 8 * idx)        # idx = vtable index (IUnknown = 0..2)
r = ffi.call_addr(method, this, arg1, arg2)
```

If the deployed runner predates hostcall 136, keep the
`import_`/`set_addr` fallback with an **unused sacrificial name** (e.g.
`GetModuleHandleW`): the tile marks the compat path.
