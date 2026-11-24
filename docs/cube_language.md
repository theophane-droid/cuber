# CUBE: a tiny Python-subset language that compiles to BCVM

CUBE is a **restricted subset of Python** that compiles to BCVM bytecode (`.bc`).

**CUBE is the standard way to talk to the implant.** The management server,
the agent (`agents/cube_agent.cube`) and all builtin job templates are plain
CUBE sources; the `.bcasm` assembler and `host(...)` calls remain available as
low-level escape hatches, but ordinary operator work never needs them.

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

## Language model (V1 + V2 scoping)

### Variable scope (V2)

Every variable is compiled to a numbered slot in the VM global table, but the
compiler now gives it **V2 scoping**. The resolution rules, in priority order:

1. **Function parameter**: read via `ARG` (assignment to a parameter name is
   still forbidden).
2. **Top-level assignment = global declaration.** A name assigned at top
   level (even `x = 0`) is a global: shared by every function and alive for
   the whole job. Hoist an assignment to the top level when a function must
   communicate state to another one.
3. **Implicit shared slot (legacy, warned).** A name referenced by several
   functions but never assigned at top level keeps the V1 shared-slot
   behavior so existing modules compile unchanged - the compiler emits a
   warning suggesting an explicit top-level declaration. Names starting with
   `__` (internal preprocessor temps) are exempt.
4. **Function local.** A name referenced by a single function becomes a
   local of that function: it gets its own slot (no collision with the same
   name in another function) and it is **released to nil on every return**
   (explicit `return` or end of body). The VM frees the stored value at that
   point (prompt memory reclamation) and the next call always starts from a
   clean state - the classic "stale state between jobs/calls" bug class is
   gone.
5. **Unknown variable = compile error.** Reading a name that is never
   assigned anywhere (typo) is rejected at compile time.

Memory notes:

- The VM frees a slot's old value on every `STORE` (`value_free`), so a local
  overwritten in a loop does not accumulate copies; the release-on-return
  additionally frees the last value as soon as the function exits, instead of
  at the end of the job. There is no tracing GC: memory is reclaimed by
  slot-overwrite + release-on-return + `gbl.clear` between jobs - the
  minimum machinery for a small binary.
- On the `raise` (error) path the VM unwinds the frame without running the
  release sequence: the locals of the failing call are reclaimed on the next
  overwrite or at job end.
- Reading a local inside its own function before it was assigned in the
  current call yields `nil` (use `istype(x, 0)`/truthiness to probe, not
  `==` which is a type error against most operands).
- `pushnil` pushes a nil value onto the stack (new opcode, also usable in
  hand-written bcasm); see `docs/bytecode.md`.

Behavioral example (also the regression test, `examples/lang_v2_scope.cube`):

```python
total_g = 0              # top-level assignment -> global

def fill_a():
    buf = "AAAA..."      # local of fill_a (released on return)

def fill_b():
    buf = "BBBB!!"       # 'buf' again: shared legacy slot (warned), or give
                         # each function its own name for true locals
```

V1 compat: modules that assigned every shared name at top level (the
recommended style) behave identically; only multi-function implicit sharing
now warns at compile time.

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
- `break` / `continue` *(inside loops only)*
- `raise expr` / bare `raise` *(raises a VM error code; bare re-raises the last one via `GETERR`)*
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

Calls any host function by name at compile time. This is the raw escape hatch;
prefer the module surface (`net.*`, `fs.*`, `text.*`, `sys.*`, ...) whenever an
equivalent exists — every hostcall the agent needs is already exposed.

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

Compile a direct VM procedure call (`CALLP`) with a **fixed** procedure id or,
more simply, a **function name defined in the same file**.

This is mainly for **dynamic procedure import** (`PROC_IMPORT`), where you import
bytecode into a well-known slot id and then call it.

Rules:
- `proc id` is an **integer literal** or the name of a function defined in the file.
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

def add(a, b):
    return a + b

def native_style():
    print("by name:", callp(add, 7, 35))
```

### `geterr()`

Returns the last VM error code (`0` = ok), without raising. Pair it with
`calltry` or a `no-fail` job to observe errors instead of dying:

```python
r = calltry(div, 10, 0)   # nil
print(geterr())           # 7 (division by zero)
```

`sys.errstr(code)` renders a code to its human-readable name.

### `type(x)` / `istype(x, code)`

`type(x)` returns the runtime type code: `0` nil, `1` int, `2` float,
`3` string, `4` bool, `5` bytes. `istype(x, code)` returns `1`/`0`.

### Other pure builtins

Real cube helper procedures, no hostcalls:

| builtin | behavior |
|---|---|
| `bool(x)` | python-style truthiness (`0`, `0.0`, `""`, `nil` -> `0`, else `1`) |
| `round(x)` | half away from zero (VM rounds, not banker's) |
| `clamp(x, lo, hi)` | pin `x` into `[lo, hi]` |
| `repeat(s, n)` | string `s` concatenated `n` times |
| `pow(a, b)` | exponentiation (`a ** b` in Python) |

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
- `args.set_hex(argc, hex-joined)` -> sets argv from a hex-joined payload (how the management agent feeds job arguments; management-side helper, agents rarely need it)

Sources: trailing command-line arguments of `cuber <file.bc> ...`, or job
arguments sent with `runbc`/`bgbc`.

### `fs.*`: filesystem (policy: allow_fs)

- `fs.read(path, soft=0)` -> bytes (soft: unreadable/missing file returns empty bytes instead of failing the job)
- `fs.write(path, data)` -> written count
- `fs.create(path)`, `fs.exists(path)`, `fs.list(path)` -> string listing

### `net.*`: non-raising TCP client helpers (policy: allow_network)

- `net.connect(host, port)` -> socket handle or -1 *(port accepts an int or a string)*
- `net.send(sock, data)` -> sent or -1
- `net.recv(sock, maxlen)` -> data or "" (empty when nothing available)
- `net.close(sock)`
- `net.poll(sock, timeout_ms)` -> `1`/`0` (readable within the timeout)
- `net.listen(host, port)` -> listener handle or -1 *(accept is non-blocking: poll-accept loops, see `examples/echo_server_loopback.cube`)*
- `net.accept(listener)` -> socket or -1

WebSocket variant (same shape, url-based):

- `ws.connect(url)` -> ws handle or -1
- `ws.send(ws, data)` / `ws.recv(ws)` / `ws.close(ws)`

### `process.*`: run external programs (policy: allow_process)

- `process.exec(cmd, [args...])` -> exit code
- `process.capture(cmd, [args...])` -> captured stdout/stderr as string
- `process.stream_open(cmd, [args...])` -> stream handle (long-running programs)
- `process.stream_read(handle, maxlen, timeout_ms)` -> chunk or `""` (like `net.recv`)
- `process.stream_close(handle)` -> `1`

See `examples/proc_stream.cube` for a poll-style read loop with `break`.

### `proc.*`: dynamic procedure import

- `proc.import_(proc id, argc, payload_bytes_or_string)` *(the trailing underscore is required: `import` is a Python keyword)*
- `proc.import_file(proc id, argc, path)`
- `proc.import_http(proc id, argc, url)` *(requires network enabled at runner level)*
- `proc.clear(min_id, max_id)` -> removes imported procedures in the id range, returns the removed count
- `gbl.clear(lo, hi)` -> resets the VM globals in [lo, hi] to nil (freed values),
  returns the number of cleared slots. Used by long-running hosts (the CUBE
  agent calls `gbl.clear(0, 127)` after each job) so a freshly imported job
  module never reads a global slot typed by a PREVIOUS job: without it, a
  module reading an accumulator-style global can die instantly with a type
  error on a loaded agent while working perfectly on a fresh one.

### `text.*`: string and regex helpers

All are non-raising and python-flavored:

- `text.find(haystack, needle[, from])` -> offset or `-1`
- `text.contains(hay, needle)` -> `1`/`0`
- `text.startswith(hay, prefix)` / `text.endswith(hay, suffix)`
- `text.replace(hay, old, new)` -> all occurrences replaced
- `text.between(s, left, right)` -> first slice between the two markers
- `text.re_match(pattern, s)` -> `1`/`0`
- `text.re_replace(pattern, s, replacement)`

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
- `time.sleep(seconds)` -> sleeps for the given (int or float) seconds
- `time.sleep_ms(ms)` -> sleeps for whole milliseconds (raw `SLEEP_MS`)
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
- `sys.errstr(code)` -> human-readable name of a VM error code
- `sys.ptr_size()` -> 4 or 8
- `sys.time_ms()` -> raw epoch milliseconds
- `sys.rand_int(lo, hi)` / `sys.rand_f01()` -> low-level randomness (`random.*` is the preferred python-parity surface)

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
- Add `and/or/not`.
- `break`/`continue`, `raise`, string/regex/bulitin helpers are all in V1 now.
