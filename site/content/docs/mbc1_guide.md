---
title: "MBC1 Guide"
---


MBC1 is a tiny, restricted Python-subset language that compiles to BCVM bytecode (`.bc`).

It is intended for writing **portable automation scripts** that run inside BCVM with a strict security policy.

## Build BCVM

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

The `mbc` runner will be located at `./build/mbc` (or `mbc.exe` on Windows).

## Compile and run an MBC1 program

Compile:

```bash
python3 tools/mbc1.py examples/lang_v1_hello.mbc1 -o examples/lang_v1_hello.bc -S
```

- `-S` also emits a `.bcasm` file alongside the output for debugging.
- The compiler automatically calls `main()` if it exists.

Run:

```bash
./build/mbc examples/lang_v1_hello.bc
```

## Language model (V1)

### Globals only (no locals)

In V1, **all variables are globals**. Function parameters exist, but any assignment creates/updates a global slot.

Implications:
- Assigning to a parameter name is not allowed.
- Temporaries in functions can interfere with each other if you reuse global names.

A future V2 can add locals (`LOADL/STOREL`).

### Calling host functions

MBC1 provides a builtin:

```python
x = host("TIME_MS")
print("t=", x)
```

Rules:
- The first argument must be a **string literal**.
- Arguments are positional only.

## Working with BYTES and MEM

### BYTES

BYTES are immutable blobs. Write operations return a **new** BYTES value.

Example:

```python
b = host("BYTES_NEW", 16)
b = host("BYTES_SET_LE", b, 0, 4, 0x11223344)
print(host("BYTES_TO_HEX", b))
```

### MEM

MEM handles represent mutable, addressable memory. Use them for out-params and complex structs.

Example:

```python
h = host("MEM_NEW", 64)
host("MEM_SET_LE", h, 0, 8, 0x1122334455667788)
ptr = host("MEM_PTR", h)
print("ptr=", ptr)
```

## Dynamic procedure replacement (runner bootstrap)

The runner supports a "bootstrap" mode that loads an external bytecode file and runs it as procedure id `1`.

```bash
./build/mbc --program program.bc
```

This is useful for deploying a single executable and swapping the payload at runtime.

## Custom `mbc` that runs with no arguments (embedded payload)

You can also build a **custom `mbc` binary** that runs a preloaded payload when executed with **no arguments** (`./mbc`).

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
./build-embed/mbc
```

See `embedded_payload.md` for details.

## Windows example: process listing via Toolhelp32 (FFI + MEM + PROCESSENTRY32W)

File:
- `examples/lang_v1_windows_toolhelp.mbc1`

Build:

```bash
python3 tools/mbc1.py examples/lang_v1_windows_toolhelp.mbc1 -o examples/lang_v1_windows_toolhelp.bc -S
```

Run (Windows, x64):

```bat
set BCVM_ALLOW_FFI=1
mbc.exe examples\lang_v1_windows_toolhelp.bc
```

Notes:
- FFI is restricted to 64-bit builds.
- The example builds a `PROCESSENTRY32W` struct in MEM, calls `Process32FirstW/NextW`, and converts `szExeFile` from UTF-16LE.
