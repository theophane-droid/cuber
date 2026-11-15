---
title: "CUBE Guide"
---


CUBE is a tiny, restricted Python-subset language that compiles to BCVM bytecode (`.bc`).

It is intended for writing **portable automation scripts** that run inside BCVM with a strict security policy.

## Build BCVM

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

The `cuber` runner will be located at `./build/cuber` (or `cuber.exe` on Windows).

## Compile and run an CUBE program

The simplest form compiles **and runs** in one command:

```bash
python3 tools/cube_lang.py examples/lang_v1_hello.cube --run
```

- `--run` compiles to a temporary `.bc` and executes it with the `cuber`
  runner (set `CUBER_BIN` to pick a specific one, e.g. the cross-compiled
  `cuber.exe`).
- Arguments after `--` are passed to the program as runtime argv.

```bash
BCVM_ALLOW_FS=1 python3 tools/cube_lang.py wrappers/fs_list.cube --run -- /etc
```

Compile only (`-o` is optional; the default output is `<src>.bc`):

```bash
python3 tools/cube_lang.py examples/lang_v1_hello.cube -S
```

- `-S` also emits a `.bcasm` file alongside the output for debugging.
- The compiler automatically calls `main()` **if your source did not call
  it already** (a top-level `main()` disables the implicit call).

Run:

```bash
./build/cuber examples/lang_v1_hello.bc [program arguments...]
```

Anything on the command line after the bytecode path is exposed to the
program through `ARGC`/`ARGV`/`ARGV_INT` or the `args.*` pseudo-module.

## Language model (V1)

### Globals only (no locals)

In V1, **all variables are globals**. Function parameters exist, but any assignment creates/updates a global slot.

Implications:
- Assigning to a parameter name is not allowed.
- Temporaries in functions can interfere with each other if you reuse global names.

A future V2 can add locals (`LOADL/STOREL`).

### Calling host functions

All common host functions have a **named, python-style surface** — prefer it:

```python
x = time.time_ms()
print("t=", x)

print(sys.platform())          # "linux" or "windows"
print(text.find("haystack", "stack"))   # 3
s = net.connect("10.0.0.5", 9090)       # port can be an int
```

The raw `host("TIME_MS")` builtin still exists as an escape hatch for
hostcalls that are not exposed yet, but programs should not need it.

### Tuning policy at runtime (CFG)

CUBE also exposes the VM config store via `config.*`:

```python
def main():
    # Enable filesystem & pin to a root
    config.set("POLY", "FS  ", 1)
    config.set("POLY", "FSRT", "/tmp/sandbox")

    # Disable fail-fast
    config.set("VMRT", "NOFL", 1)
```

See `docs/security_policy.md` for the full list of policy keys.

## Working with BYTES and MEM

### BYTES

BYTES are immutable blobs. Write operations return a **new** BYTES value.

Example:

```python
b = bytes.new(16)
b = bytes.set_le(b, 0, 4, 0x11223344)
print(bytes.to_hex(b))
```

### MEM

MEM handles represent mutable, addressable memory. Use them for out-params and complex structs.

Example:

```python
h = mem.new(64)
mem.set_le(h, 0, 8, 0x1122334455667788)
ptr = mem.ptr(h)
print("ptr=", ptr)
```

## Dynamic procedure replacement (runner bootstrap)

The runner supports a "bootstrap" mode that loads an external bytecode file and runs it as procedure id `1`.

```bash
./build/cuber --program program.bc
```

This is useful for deploying a single executable and swapping the payload at runtime.

## Dynamic procedure import inside CUBE

CUBE can import bytecode into a procedure slot at runtime and then call it
with `callp()`, or with `calltry()`, which never raises on a nonzero
procedure status (ideal for supervision code: the caller continues even when
the imported module fails).

See:
- `examples/lang_v1_dyn_import_file.cube` (imports from disk)
- `examples/lang_v1_dyn_import_http.cube` (imports over HTTP)

When a host program imports foreign modules, compile both sides in separate
namespaces:

```bash
# host / agent: proc ids 300+, helpers 65000+, global slots 128+
python3 tools/cube_lang.py host.cube -o host.bc --globals-base 128

# dynamically imported jobs: proc ids 3000+, helpers 6000+, global slots 0-127
python3 tools/cube_lang.py job.cube -o job.bc --proc-id-base 3000 --helper-base 6000
```

Unload imported modules with `proc.clear(min_proc_id, max_proc_id)`, the
reference agent clears 3000-64999 after every job.

## Custom `cuber` that runs with no arguments (embedded payload)

You can also build a **custom `cuber` binary** that runs a preloaded payload when executed with **no arguments** (`./cuber`).

This uses the same bootstrap mechanism, but the payload bytecode is embedded into a dedicated binary section at build time.

Important: the embedded payload must be a **module** (it must end with `RET`, not `HALT`).

Build:

```bash
cmake -S . -B build-embed -DCMAKE_BUILD_TYPE=Release \
  -DBCVM_EMBED_PAYLOAD=ON \
  -DBCVM_EMBED_PAYLOAD_PATH=examples/payload_hello_module.bc
cmake --build build-embed
```

Run:

```bash
./build-embed/cuber
```

See `embedded_payload.md` for details.

## Windows example: process listing via Toolhelp32 (FFI + MEM + PROCESSENTRY32W)

File:
- `examples/lang_v1_windows_toolhelp.cube`

Build:

```bash
python3 tools/cube_lang.py examples/lang_v1_windows_toolhelp.cube -o examples/lang_v1_windows_toolhelp.bc -S
```

Run (Windows, x64):

```bat
set BCVM_ALLOW_FFI=1
cuber.exe examples\lang_v1_windows_toolhelp.bc
```

Notes:
- FFI is restricted to 64-bit builds.
- The example builds a `PROCESSENTRY32W` struct in MEM, calls `Process32FirstW/NextW`, and converts `szExeFile` from UTF-16LE.
