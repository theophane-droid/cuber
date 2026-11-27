---
title: "bcvm_lib (embedding the VM)"
---


`bcvm_lib` is the C library exposing the VM and the hostcalls. The `cuber`
binary is a thin runner built on top of it.

This document covers the public API (headers in `include/`), the execution
model, config and policies, build options, and how to embed bcvm_lib in
your own binary.

## Public API

Main header: `include/bcvm.h`.

### Loading bytecode

- `bool bc_load_file(const char* path, Bytecode* out);`
- `bool bc_load_mem(const uint8_t* buf, size_t sz, Bytecode* out);`
- `void bc_free(Bytecode* bc);`

`Bytecode` contains the pools (ints/floats/strings) plus the code section.
String pools are refcounted; `bc_free` only releases the pool's own
references, so values still alive elsewhere stay valid (module unload is
safe).

### Creating / running a VM

- `VM* vm_create(const Bytecode* bc, Host* host, Policy* policy);`
- `int vm_execute(VM* vm, int max_steps);`
- `void vm_destroy(VM* vm);`

Conventions:

- `vm_execute` returns `0` on a normal stop (top-level `HALT`), `-1` on a
  fatal stop; inspect `bcvm_get_last_error()` for the reason.
- `max_steps <= 0` means "no limit" (the policy default applies).

Errors are `BcErr` enum codes (`include/bcvm.h`); human-readable names come
from `const char* bcvm_errstr(int err)`.

### Dynamic procedures (module imports)

- `int vm_proc_import(VM* vm, uint16_t id, uint8_t argc, const uint8_t* bc_blob, size_t bc_len);`
 , registers/overwrites a proc (proc id `id`) bound to an owned bytecode module.
- `int bcvm_proc_clear(VM* vm, uint16_t min_id, uint16_t max_id);`
 , deletes every registered proc in `[min_id, max_id]`, freeing module-owned
  bytecodes; returns the number of removed entries.

Procedures and globals are shared between the main bytecode and imported
modules, plan namespaces accordingly (see `system_procs.md`; the CUBE
compiler implements the convention with `--proc-id-base` / `--globals-base`).

### Host / Policy

- `Host* host_create(void);` / `void host_destroy(Host*);`
- `void host_set_args(Host*, int argc, const char* const* argv);`
 , runtime argv exposed to bytecode via ARGC/ARGV/ARGV_INT.
- `Policy* policy_default(void);`
- `Policy* policy_from_env(void);`
- `void policy_destroy(Policy*);`

`policy_from_env()` reads `BCVM_*` environment variables (see
`security_policy.md`).

### Errors

- `int bcvm_get_last_error(VM* vm);`
- `const char* bcvm_errstr(int err);`

## Values and stack

- `STRING` and `BYTES` are refcounted (mind `value_copy` / `value_free`).
- The VM stack holds at most `BCVM_MAX_STACK` entries.
- Globals: `BCVM_MAX_GLOBALS` slots, shared by all modules.

## Config store (CFG)

The VM embeds a typed `CFG` store (FourCC cat/key) reachable from bytecode
through `CFG_SET/GET/DEL/HAS`:

- `cat='VMRT' key='NOFL'` toggles **nofail** mode (keep running after
  errors instead of stopping).
- `cat='POLY' key='NET |PROC|FS  |FSRT|...'` overrides the live policy at
  runtime.

See `security_policy.md` for the complete key table.

## Build (Linux / Windows)

### Relevant CMake options

- `-DBCVM_ENABLE_CURL=ON|OFF`: HTTP hostcalls via libcurl.
- `-DBCVM_ENABLE_WINHTTP=ON|OFF`: HTTP hostcalls via the native WinHTTP
  backend (Windows only; default ON when building for Windows without libcurl).
- `-DBCVM_ENFORCE_STATIC_CURL_RELEASE=ON`: **force static** libcurl in Release.
- `-DBCVM_ENABLE_DEBUG_API=ON`: build `bcvm_shared` + the debug API for the
  Python debugger (ON by default in Debug builds).

### Linux: static libcurl in Release

In Release, with `BCVM_ENABLE_CURL=ON` and static enforcement on, CMake:
- locates `libcurl.a` via `pkg-config --variable=libdir libcurl`
- links all static deps via `pkg-config --static --libs libcurl`

If `libcurl.a` is missing, install the curl "static/dev" package.

### Windows: static libcurl

Recommended: vcpkg static triplet:

- `vcpkg install curl:x64-windows-static`
- configure with the vcpkg toolchain and `-DBCVM_ENABLE_CURL=ON`.

Release fails on purpose when only a dynamic libcurl is found.

### Cross-compiling to Windows

See `build_and_linking.md`; the MinGW-w64 toolchains are preconfigured and
warning-clean (verified in the test workflow, optionally smoke-run under
Wine).

## Embedding in your binary

1. Link `bcvm_lib` into your project.
2. Create a `Host` and a `Policy`.
3. Load a `Bytecode` and create the VM.
4. Run `vm_execute`.

Pseudo-code:

```c
Bytecode bc = {0};
bc_load_file("prog.bc", &bc);
Host* h = host_create();
host_set_args(h, argc - 1, argv + 1);   /* optional runtime argv */
Policy* p = policy_from_env();
VM* vm = vm_create(&bc, h, p);
int rc = vm_execute(vm, 0);             /* 0 = HALT, -1 = fatal */
if (rc != 0) fprintf(stderr, "vm error %d (%s)\n",
                     bcvm_get_last_error(vm),
                     bcvm_errstr(bcvm_get_last_error(vm)));
vm_destroy(vm);
policy_destroy(p);
host_destroy(h);
bc_free(&bc);
```
