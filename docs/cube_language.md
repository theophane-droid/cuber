# CUBE: a tiny Python-subset language that compiles to BCVM

CUBE is a **restricted subset of Python** that compiles to BCVM bytecode (`.bc`).

The parser is CPython's own `ast` module, so your source must be valid Python syntax,
but only a small set of constructs is allowed.

This is a **V1 compiler**: it targets the current VM opcode set and does not require
any VM changes.

## Quick start

Compile:

```bash
python3 tools/cube_lang.py examples/lang_v1_hello.cube -o examples/lang_v1_hello.bc -S
```

Run:

```bash
./build/cuber examples/lang_v1_hello.bc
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
CUBE checks `status` and emits `RAISE` if it is non-zero.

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

### `str(x)`

Renders any value to a string (`TOSTR` opcode).

### `int(x)` / `float(x)`

Pure VM opcode conversions (`TOINT`/`TOFLT`), no hostcall:
`int(3.9)` truncates towards zero like Python's `int()` on floats.

### `len(x)` / `abs(x)` / `min(a, b)` / `max(a, b)`

Real cube helper procedures (`__cuber_len`, `__cuber_abs`, `__cuber_min`,
`__cuber_max`), not hostcalls: `len` works on strings and bytes, `min`/`max`
compare with the VM ordering, `abs` negates negatives.

```python
def main():
    s = "hello cube"
    b = bytes.new(4)
    print(len(s), len(b))   # 10 4
    print(min(3, 7), max(3, 7), abs(-5))
    return 0
```

### `config.set(cat, key, value)` / `config.get(cat, key)`

CUBE can access the VM config store (CFG opcodes) using a Python-like surface:

```python
def main():
    # Enable network at runtime
    config.set("POLY", "NET ", 1)

    # Disable fail-fast (NOFAIL)
    config.set("VMRT", "NOFL", 1)
```

Supported methods:

- `config.set(cat, key, value)` -> `CFG_SET` (returns a dummy `0`)
- `config.get(cat, key)` -> `CFG_GET` (returns the stored value)
- `config.has(cat, key)` -> `CFG_HAS` (returns `0/1`)
- `config.delete(cat, key)` -> `CFG_DEL` (returns a dummy `0`)

`cat` and `key` can be:
- a **4-char string literal** (e.g. `"POLY"`, `"NET "`, `"FS  "`), compiled to a 32-bit FourCC integer
- or any expression that evaluates to an `int` at runtime

See `docs/security_policy.md` for the built-in policy keys.

### `callp(proc id, *args)` / `calltry(proc id, *args)`

Compile a direct VM procedure call (`CALLP`) with a **fixed** procedure id.

This is mainly for **dynamic procedure import** (`PROC_IMPORT`), where you import
bytecode into a well-known slot id and then call it.

Rules:
- `proc id` must be an **integer literal** in V1.
- `callp` **raises** the procedure status when it is nonzero (`errors.md`).
- `calltry` never raises: it drops the status and returns the result value
  (nil when the call failed). Use it for supervision code that must keep
  running when an imported module errors out.

Example:

```python
def main():
    err = proc.import_file(200, 2, "examples/remote_add_module.bc")
    print("import_err=", err)
    print("result=", callp(200, 7, 35))
```

## Pseudo-modules (ergonomic surface)

CUBE exposes a few **compile-time** pseudo-modules (they do not exist at runtime).
They compile directly to hostcalls or VM opcodes.

### `mem.*`: managed memory handles

Maps to `HOST MEM_*` calls (see `docs/host_api.md`). Useful for preparing native
layouts for FFI:

- `mem.new(size)`
- `mem.ptr(handle)`
- `mem.get_le(handle, off, width)` / `mem.set_le(handle, off, width, value)`
- `mem.read(handle, off, len)` / `mem.write(handle, off, bytes)`
- `mem.scope_push()` / `mem.scope_pop()` / `mem.promote(handle)`

### `bytes.*`: immutable buffers

Maps to `HOST BYTES_*` calls.

### `enc.*`: encoding helpers

Maps to helpers like `STR_TO_CSTRZ`, `BYTES_CSTRZ_TO_STR`, `STR_TO_UTF16LEZ`,
`BYTES_UTF16LEZ_TO_STR`, etc.

### `ffi.*`: dynamic FFI

- `ffi.import_(lib, sym)` -> `FFI_IMPORT`
- `ffi.call(fn_handle, *args)` -> `FFI_CALL`
- `ffi.last_err()` / `ffi.clear_err()` / `ffi.close_lib(lib)`

### `struct(...)` + `ptr.*` + big-endian helpers

CUBE supports a compile-time `struct(...)` directive to describe native layouts,
generating ergonomic accessors like `MYSTRUCT.field(h)` and `MYSTRUCT.addr_field(h)`.

It also provides:
- `ptr.*` helpers (`ptr.of`, `ptr.from_mem`, ...)
- `mem.get_be` / `mem.set_be` and `bytes.get_be` / `bytes.set_be`

See: `docs/cube_structs.md`.

### `args.*`: runtime argv (set by the runner or the management server)

- `args.count()` -> number of arguments
- `args.get(i)` -> argument `i` as a string
- `args.get_int(i, default)` -> argument `i` parsed as base-10 int

Sources: trailing command-line arguments of `cuber <file.bc> ...`, or job
arguments sent with `runbc`/`bgbc`.

### `fs.*`: filesystem (policy: allow_fs)

- `fs.read(path, soft=0)` -> bytes (soft: unreadable/missing file returns empty bytes instead of failing the job)
- `fs.write(path, data)` -> written count
- `fs.create(path)`, `fs.exists(path)`, `fs.list(path)` -> string listing

### `net.*`: non-raising TCP client helpers (policy: allow_network)

- `net.connect(host, port)` -> socket handle or -1
- `net.send(sock, data)` -> sent or -1
- `net.recv(sock, maxlen)` -> data or "" (empty when nothing available)
- `net.close(sock)`

### `process.*`: run external programs (policy: allow_process)

- `process.exec(cmd, [args...])` -> exit code
- `process.capture(cmd, [args...])` -> captured stdout/stderr as string

### `proc.*`: dynamic procedure import

- `proc.import(proc id, argc, payload_bytes_or_string)`
- `proc.import_file(proc id, argc, path)`
- `proc.import_http(proc id, argc, url)` *(requires network enabled at runner level)*

### `vm.*`: checkpoints (rollback safety)

Checkpoints snapshot VM state so you can **rollback** after running untrusted code.

- `vm.ckpt_push([flags])` -> returns a checkpoint id
- `vm.ckpt_commit([id])` -> drops the checkpoint
- `vm.ckpt_rollback([id])` -> restores snapshot then drops it

`flags` is a bitmask (default: ALL):

- `1` = stack
- `2` = globals
- `4` = config *(and policy mirrors derived from config)*

Passing `id` is optional; `0` means "top of checkpoint stack".

### `vm.introspect`: live introspection

- `vm.introspect(what)` -> returns a string snapshot of the VM's own state
  (detailed table in the host API doc, `VM_INTROSPECT (143)`)

`what`: `0` stat line, `1` procs, `2` MEM handles, `3` sockets, `4` config
store, `5` non-nil globals, `6` resolved FFI symbols, `7` installed dispatch
hooks. Any other value fails the host call (a runtime error). Used by the
`vm` builtin - handy to leak-check a long-running beacon.

### `time.*`: python-parity clock

- `time.time()` -> epoch seconds as a float (divided from TIME_MS)
- `time.sleep(seconds)` -> sleeps for the given (int or float) seconds; the
  underlying SLEEP_MS is also the beacon's quiescent point (memory sealing
  applies while sleeping)
- `time.time_ms()` -> raw epoch milliseconds

### `random.*`: python-parity randomness

- `random.randint(lo, hi)` -> inclusive random integer in `[lo, hi]`
- `random.random()` -> float in `[0, 1)`

### `hook.*`: FFI dispatch hooks (policy: allow_ffi)

Redirect any `ffi.call` to a resolved symbol into a bytecode proc at
runtime. The proc receives the original arguments and its integer return
value becomes the `ffi.call` result:

```python
def proc_3100():
    # runs instead of the native getpid(); chain to the real one via
    # its __orig.getpid alias
    real = ffi.call(ffi.import_("libc.so.6", "__orig.getpid"))
    return real + 1000

def main():
    f = ffi.import_("libc.so.6", "getpid")
    hid = hook.install(f, 3100)     # -> hook id (nil on error)
    r = ffi.call(f)                 # -> proc_3100
    hook.remove(hid)                # native path restored
```

- `hook.install(ffi_handle, proc_id)` -> hook id (`int`) or `nil`
- `hook.remove(hook_id)` -> `1` if a hook was removed, else `0`
- arity mismatch or missing proc falls through to the native call (soft-fail)
- reentrancy safe: `ffi.call` on the hooked symbol from inside the hook proc
  reaches the native original directly

Typical purple uses (see `examples/lang_v1_hook_*.cube`): hook `Sleep` and
self-encrypt memory during the wait (sleep obfuscation), rewrite
`CreateRemoteThread`, or instrument any API without touching process or
program on disk.

Example: `examples/lang_v1_ckpt_rollback.cube`.

### `http.*`: normalized HTTP helpers

`HTTP_REQUEST` returns **two** stack values (`status`, `body`). In CUBE V1, every
expression must leave exactly one value on the stack, so you should use:

- `http.request_body(method, url, [body], [headers])` -> returns `body` and discards `status`
- `http.request_status(method, url, [body], [headers])` -> returns `status` and discards `body`

### `sys.*`: small system helpers

- `sys.platform()` -> `"linux"` or `"windows"`
- `sys.os_name()` -> OS name string
- `sys.cwd()` -> current working directory
- `sys.chdir(path)` -> change working directory
- plus `sys.ptr_size()`, `sys.time_ms()`, `sys.rand_int(min,max)`, `sys.rand_f01()`

- `sys.os_name()` / `sys.ptr_size()`
- `sys.time_ms()`
- `sys.rand_int(lo, hi)` / `sys.rand_f01()`

## Known limitations (V1)

- No `None` literal (no `PUSH_NIL` opcode yet).
- No local variables.
- No keyword args, no `*args/**kwargs`.
- Calls are limited to `name(...)` and `module.func(...)` (pseudo-modules only).
- No attribute access on values (no `obj.method(...)`).
- No `and/or/not` (yet).

## Roadmap to V2

- Add locals (`LOADL/STOREL`) + per-function local count.
- Add `PUSH_NIL` and `PUSHB` or equivalent.
- Add `and/or/not`, `break/continue`.
- Add a small standard library in bytecode.
