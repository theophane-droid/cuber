---
title: "Debugger runtime (Python)"
---


The project ships an interactive VM debugger: `tools/bcdbg_rt.py`.

Goals:
- step / run the VM instruction by instruction
- invoke hostcalls manually (to test and diagnose them)
- dump MEM handle memory
- continuously display the last VM error and `FFI_LAST_ERR` (on Windows:
  `GetLastError()`)

## Build (Debug)

The debugger relies on a shared library built only in Debug: `bcvm_shared`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBCVM_ENABLE_DEBUG_API=ON
cmake --build build -j
```

## Usage

```sh
python3 tools/bcdbg_rt.py examples/arith.bc --build-dir build
```

### Commands

- `:s` — step (one instruction)
- `:r [N]` — run (until HALT / error, optionally N steps)
- `:k [N]` — show the top of the stack (N values)
- `:h HOSTNAME [args...]` — invoke a hostcall (e.g. `:h TIME_MS`)
- `:m HANDLE OFF LEN` — dump memory (`MEM_READ`) as a hex dump
- `:q` — quit

Everything else is executed as Python (with access to `rt` and
`struct(...)`).

### Examples

```text
:h TIME_MS
:h MEM_NEW 32
:m 1 0 32
```

### Structs (in the REPL)

```python
HDR = struct("""
HDR le pack=1:
  magic u32
  ver   u16
""")
h = HDR.new()
HDR.zero(h)
HDR.set(h, "magic", 0x41424344)
HDR.get(h, "magic")
HDR.addr(h, "magic")
```

## Windows notes

To display `GetLastError()`, the prompt calls the `FFI_LAST_ERR` hostcall.
Make sure the FFI policy is enabled if you use it.

A quick smoke test runs the debugger end to end:

```sh
bash tools/test_bcdbg_rt_smoke.sh
```
