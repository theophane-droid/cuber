---
title: "Examples"
---


The `examples/` folder contains small `.bcasm` and compiled `.bc` programs.

## Quick start

```sh
python3 tools/bcasm.py examples/arith.bcasm -o examples/arith.bc --globals 8
cmake -S . -B build
cmake --build build
./build/mbc examples/arith.bc
```

## Notable examples

- `arith.bcasm` — arithmetic and stack basics
- `config.bcasm` — config (CFG_SET/CFG_GET) usage
- `http_get_example.bcasm` — HTTP GET via libcurl hostcall
- `dyn_proc_http_import_and_call.bcasm` — dynamic procedure import (module loading)
- `processentry32w_pack.bcasm` — **packs/unpacks a Windows struct** using BYTES + UTF-16LE
- `bytes_helpers.bcasm` — BYTES helper primitives (find/eq/append/hex)
- `mem_handles_demo.bcasm` — MEM handles (scopes, stable pointers, in-place writes) + UTF-16LE decode
- `windows_process_list_toolhelp.bcasm` — Windows-only: list processes using Toolhelp32 via **dynamic FFI** + MEM + UTF-16LE decode
- `payload_hello_module.bcasm` — module-style payload (RET, no HALT), runnable with `mbc --program` or as an embedded payload build (see `embedded_payload.md`)

If you add a new hostcall, prefer to add a dedicated example demonstrating its usage.
---

## MBC1 programs

- `examples/lang_v1_hello.mbc1` — hello world
- `examples/lang_v1_fizzbuzz.mbc1` — fizzbuzz
- `examples/lang_v1_windows_toolhelp.mbc1` — Windows Toolhelp32 process listing using MEM + FFI

