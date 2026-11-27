---
title: "Architecture & execution model"
---


BCVM is a small stack-based bytecode VM. The runtime is split into a few
clear layers, with one rule that shapes everything: **the interpreter must
survive hostile bytecode.**

## Components

- **VM / interpreter** (`vm_core.c`, `vm_exec.c`): stack, globals, constant
  pools, opcode dispatch, procedure table, error raising/unwinding.
- **Bytecode loader** (`bytecode.c`): parses the `.bc` header, loads pools
  and the code section. Module pools hold *references*; module unload is
  reference-safe (see "Module isolation" below).
- **Values** (`value.c`, `bcvm.h`): tagged `Value`
  (NIL/BOOL/INT/FLOAT/STRING/BYTES) with refcounted strings and byte buffers.
- **Host layer** (`src/host*.c`, by domain): the syscall-like hostcall surface
  (print, strings, files, processes, networking, HTTP/WebSocket, runtime argv,
  dynamic FFI). Split for auditability:
  - `host.c`: shared plumbing (argument push/pop, policy checks, socket
    tables, process-stream table, host lifecycle) and the `host_call`
    dispatcher
  - `host_ffi.c`, `host_mem.c`, `host_net.c`, `host_proc.c`, `host_text.c`,
    `host_fs.c`, `host_introspect.c`: the translators, one domain each
  - `host_internal.h` (src/): the private seam between them (`struct Host`,
    internal tables, shared helper declarations)
  Plus the BYTES/MEM managed memory layer.
- **Platform layer** (`platform_posix.c` / `platform_win.c`): OS-specific
  implementations, including the **guarded native call** primitive used by
  the FFI hostcalls.
- **Policy** (`policy.c`, `vm_cfg.c`): runtime permissions; typed config store
  allows bytecode to change its own policy at runtime (`CFG_SET`).
- **CLI runner** (`main.c`): builds Policy/Host/VM, wires command-line
  arguments as runtime argv, executes, reports the final error code.

## Execution flow

```mermaid
flowchart LR
  BC[bytecode .bc] -->|bc_load_file / PROC_IMPORT| VM[VM]
  subgraph Runtime
    VM -->|opcodes| Exec[vm_core]
    Exec -->|HOST id,argc| Host[host.c]
    Host --> OS[(OS / libc / FFI targets)]
  end
  Policy[Policy (env/CLI/CFG)] --> Exec
  Policy --> Host
```

1. `vm_execute()` repeatedly calls `vm_step_once()` until `HALT` at top level
   (`rc > 0`), a fatal condition (`rc < 0`), or the step budget expires.
2. Each opcode validates its operands and stack slots; violations raise a
   typed `BcErr` code (see `errors.md`).
3. `HOST <id> <argc>` dispatches to a hostcall. A failed hostcall behaves
   like any other error (raise), except a few documented hostcalls that
   return failure *values* instead (FFI calls, `NET_*_TRY`, ...).

## Error model and crash isolation

Two independent mechanisms keep the process alive:

- **VM-level errors** (bad opcode, stack under/overflow, bad import, type
  errors, hostcall failure, ...) raise a typed code. With fail-fast (the
  default) the program aborts cleanly with a diagnostic. With `NOFL`
  (non-fatal mode, settable from bytecode) the error unwinds only the
  failing procedure frame and execution continues; `GETERR` exposes the
  last code. `bcvm_errstr()` names every code for the host program.
- **Native faults** (only reachable through dynamic FFI, where no signature
  information exists): `sys_ffi_call_guarded()` wraps every native invocation.
  On POSIX, SIGSEGV/SIGBUS/SIGFPE/SIGILL handlers + `sigsetjmp/siglongjmp`
  recover the fault; on Windows a vectored exception handler does the same.
  The calling bytecode receives `nil` and `FFI_LAST_ERR == 6` instead of a
  number. The runner survives.
- **HALT semantics**: `HALT` ends the program only at the top level. Inside a
  procedure frame (e.g. a dynamically imported module invoked with `CALLP`),
  `HALT` returns from that frame with a nil result. A misbehaving module
  cannot terminate its host.

## Procedure model

Procedures are identified by a 16-bit numeric proc id, stored in a hashed table
(`BCVM_MAX_PROC` slots). A proc entry can point at an address in the initial
bytecode or be bound to an imported module:

- `PROCSET proc id argc addr` registers/overwrites a proc; the VM warns when
  writing proc ids in the reserved system range (0-99).
- `CALLP proc id argc` pushes a frame, saves the caller's bytecode binding and
  resumes after the operands on `RET`/`HALT`-in-frame.
- `HASH`-addressed writes mean duplicate registrations overwrite in place;
  module imports (`vm_proc_import`, `PROC_IMPORT` hostcall) bind the whole
  imported module as one owned bytecode (freed when the proc is deleted,
  replaced, or the VM is destroyed).

**proc-id namespaces** (enforced by convention through the compiler, see
`system_procs.md`): system 0-99, management-agent 100-299, host-program
300-2999 (cube auto-assignment base), dynamically imported job modules
3000-64999 (cleared with `PROC_CLEAR`), compiler helpers 6000+ (job modules)
/ 65000+ (host programs).

## Global model and module isolation

The VM has a single flat global table (`BCVM_MAX_GLOBALS` slots). All
modules share it, which is why the CUBE compiler relocates each module's
globals through `--globals-base`:

- host/base program: `--globals-base 128` (slots 128-255)
- dynamically imported job modules: slots 0-127 (default base 0, capped)

Procedures and globals are the only cross-module shared state. The managed
string's **refcounted pools** make unloading safe: `bc_free` drops only the
pool's own reference, so values still held by the host survive module
unload and die with their last value.

## Managed memory (BYTES + MEM)

For native interop without raw pointers, BCVM provides:

- **BYTES**: immutable refcounted buffers (functional style, safe sharing).
- **MEM handles**: pinned, mutable blocks with stable addresses, tracked by
  the runtime, optionally scoped (`MEM_SCOPE_PUSH/POP`).

See `memory_layer.md`.

## Sizing

The interpreter is built for small footprints: `-Os`, function/data section
GC, no required third-party libraries (libcurl is optional and off by
default; on Windows the HTTP hostcalls fall back to the native winhttp.dll,
so no third-party dependency either). A stripped static-linked Release build
is tens of KB; dedicated
sections in `build_and_linking.md` track the flags.

## Code layout policy

One file per domain, and a hard size cap: **every code file (.c/.h/.py/.sh/
.cube) stays under 900 lines**, checked on every regression run
(`tools/check_file_sizes.sh`). A file that outgrows the cap is split by
domain rather than grown - the same rule that produced `src/host_*.c`,
`server/cube_*.py` and `tools/cubelib/cube_*.py`, all of which are direct
splits of former monoliths (`src/host.c`, `server/cube_server.py`,
`tools/cube_lang.py`) with unchanged behavior and, for the C side,
unchanged binary size.
