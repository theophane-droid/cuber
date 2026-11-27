---
title: "Examples and wrappers"
---


## wrappers/: ready-to-use job modules

The `wrappers/` folder ships small, self-contained CUBE job modules that run
standalone or under the management server. List and usage in
`wrappers/README.md`; build and smoke-test them with `bash wrappers/build.sh`.

| wrapper | purpose |
|---|---|
| `sysinfo` | platform, pointer width, cwd, time |
| `fs_list` | directory listing (arg or `.`) |
| `file_peek` | file size + hex dump head |
| `file_write` | write arguments as a text file |
| `net_probe` | TCP connect probe |
| `exec_capture` | run a program, capture stdout |
| `native_os_pid` | native OS PID via dynamic FFI (cross-platform) |

## examples/: language and VM feature tours

Every example is a plain CUBE source (`.cube`); the `.bc` files are build
artifacts, and `.bcasm` remains only as a debugging output format (`-S`).

Compile and run in one step:

```sh
python3 tools/cube_lang.py examples/arith.cube --run
```

### Core language and data types

| example | demonstrates |
|---|---|
| `arith.cube` | arithmetic and stack basics |
| `strings.cube` / `str_ops.cube` | strings, comparisons, `text.*` helpers |
| `bytes_helpers.cube` | BYTES helpers (find/eq/append/hex) |
| `time.cube` | `time.*` clock helpers |
| `lang_v1_stdlib.cube` | pure-VM stdlib (len/abs/min/max/bool/clamp/round/repeat/pow) |
| `lang_v1_structs_smoke.cube` | struct declarations |
| `lang_v1_endian_be.cube` | big-endian helpers |

### Errors, config and policy

| example | demonstrates |
|---|---|
| `error.cube` / `errors_failfast.cube` / `errors_nofail.cube` | typed errors, fail-fast vs nofail, `raise` |
| `proc_error_handling.cube` | errors inside a procedure don't crash the VM (`calltry` + `geterr`) |
| `config.cube`, `cfg_typed_values.cube`, `cfg_float_string_type.cube`, `cfg_bytes_roundtrip.cube` | config store, `type()`/`istype()`, typed and bytes values |
| `policy_cfg_insecure_tls.cube` | runtime policy toggles |
| `file_io.cube` | `fs.*` read/write |
| `regex_replace.cube` | `text.re_replace` |

### Procedures and dynamic modules

| example | demonstrates |
|---|---|
| `proc_basic_add.cube` / `proc_factorial.cube` | procedure calls, recursion |
| `proc_capture.cube` | policy-gated `process.capture` |
| `proc_swap.cube` | `callp` by function name |
| `proc_stream.cube` | `process.stream_*` poll loops, `break` |
| `proc_overwrite_delete.cube` | `proc.import_` + `proc.clear` + `geterr` |
| `dyn_proc_http_import_and_call.cube` | dynamic module import over HTTP |
| `remote_add_module.cube` / `payload_hello_module.cube` | job-style modules (`def proc_3000`) for the management server |

### Networking

| example | demonstrates |
|---|---|
| `echo_server_loopback.cube` / `echo_client_loopback.cube` | non-blocking listen + poll/accept loops, connect |
| `http_get_example.cube`, `http_post_headers.cube` | HTTP (libcurl / WinHTTP builds) |
| `http_insecure_tls.cube` | TLS verification off |
| `ws_echo_example.cube` | WebSocket client |

### FFI, hooks and low-level demo

| example | demonstrates |
|---|---|
| `ffi_getpid_puts.cube` | manual libc FFI |
| `mem_handles_demo.cube` | MEM handles (scopes, stable pointers, in-place writes) + UTF-16LE decode |
| `processentry32w_pack.cube` | packing/unpacking a Windows struct with BYTES + UTF-16LE |
| `windows_process_list_toolhelp.cube` | pointer to the Toolhelp32 process walk |
| `lang_v1_dyn_import_file.cube` / `lang_v1_dyn_import_http.cube` | runtime module import helpers |
| `lang_v1_hook_getpid.cube` | FFI dispatch hook: intercept getpid, rewrite result, chain to `__orig` (Linux) |
| `lang_v1_hook_sleep_encrypt.cube` | sleep obfuscation: hook Sleep/usleep, XOR-encrypt own payload in memory during the wait, restore on wake (Linux + Windows) |
| `lang_v1_hook_createremotethread.cube` | redefine CreateRemoteThread from bytecode: deny-and-log, native path untouched (Windows) |

### VM-internal examples

| example | demonstrates |
|---|---|
| `lang_v1_hello.cube` | hello world |
| `lang_v1_fizzbuzz.cube` | loops, conditions, printing |
| `lang_v1_endian_be.cube` | big-endian helpers |
| `lang_v1_mem_bytes_smoke.cube` | BYTES + MEM smoke test |
| `lang_v1_ckpt_rollback.cube` | VM checkpoint/rollback |
| `lang_v1_linux_getcwd.cube` | manual libc FFI (Linux) |
| `lang_v1_windows_getcomputername.cube` | FFI with UTF-16 OUT buffer (Windows) |
| `lang_v1_windows_toolhelp.cube` | Toolhelp32 process walk via FFI + MEM (Windows, 64-bit) |

The full test suite for this directory is `tools/test_cube_examples.sh`.

## nativeffi pack: `examples/nativeffi_pack/`

Dedicated native-FFI demos, including deliberate-fault isolation tests on
both platforms; catalogued in `cube_native_ffi.md`. Run them via
`BCVM_ALLOW_FFI=1 bash tools/test_nativeffi_pack.sh`.

If you add a new hostcall, prefer adding a dedicated example demonstrating
its usage, and wire it into one of the scripts above.
