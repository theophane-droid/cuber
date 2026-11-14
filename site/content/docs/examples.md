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

Assemble and run (bcasm examples):

```sh
python3 tools/bcasm.py examples/arith.bcasm -o examples/arith.bc --globals 8
./build/cuber examples/arith.bc
```

### Bytecode / bcasm

| example | demonstrates |
|---|---|
| `arith.bcasm` | arithmetic and stack basics |
| `config.bcasm` | config store (CFG_SET/CFG_GET) |
| `error.bcasm` / `errors_*.bcasm` | typed errors, fail-fast vs nofail |
| `str_ops.bcasm`, `strings.bcasm` | strings and comparisons |
| `bytes_helpers.bcasm` | BYTES helpers (find/eq/append/hex) |
| `mem_handles_demo.bcasm` | MEM handles (scopes, stable pointers, in-place writes) + UTF-16LE decode |
| `proc_*.bcasm` | procedure call system: args, recursion, capture, replacement |
| `dyn_proc_http_import_and_call.bcasm` | dynamic module import over HTTP |
| `http_get_example.bcasm`, `http_post_headers.bcasm` | HTTP hostcalls (libcurl builds) |
| `echo_server_loopback.bcasm` / `echo_client_loopback.bcasm` | TCP listen/accept and connect |
| `processentry32w_pack.bcasm` | packing/unpacking a Windows struct with BYTES + UTF-16LE |
| `payload_hello_module.bcasm` | module-style payload (RET), for `--program` and embedded builds |

### CUBE (`.cube`)

Run directly with:

```sh
python3 tools/cube_lang.py examples/lang_v1_hello.cube --run
```

| example | demonstrates |
|---|---|
| `lang_v1_hello.cube` | hello world |
| `lang_v1_fizzbuzz.cube` | loops, conditions, printing |
| `lang_v1_endian_be.cube` | big-endian helpers |
| `lang_v1_mem_bytes_smoke.cube` | BYTES + MEM smoke test |
| `lang_v1_structs_smoke.cube` | struct declarations |
| `lang_v1_ckpt_rollback.cube` | VM checkpoint/rollback |
| `lang_v1_dyn_import_file.cube` | runtime module import from disk |
| `lang_v1_dyn_import_http.cube` | runtime module import over HTTP |
| `lang_v1_linux_getcwd.cube` | manual libc FFI (Linux) |
| `lang_v1_linux_getcwd_auto.cube`, in nativeffi pack | auto-mode FFI |
| `lang_v1_windows_getcomputername.cube` | FFI with UTF-16 OUT buffer (Windows) |
| `lang_v1_windows_toolhelp.cube` | Toolhelp32 process walk via FFI + MEM (Windows, 64-bit) |
| `lang_v1_hook_getpid.cube` | FFI dispatch hook: intercept getpid, rewrite result, chain to `__orig` (Linux) |
| `lang_v1_hook_sleep_encrypt.cube` | sleep obfuscation: hook Sleep/usleep, XOR-encrypt own payload in memory during the wait, restore on wake (Linux + Windows) |
| `lang_v1_hook_createremotethread.cube` | redefine CreateRemoteThread from bytecode: deny-and-log, native path untouched (Windows) |

The full test suite for this directory is `tools/test_cube_examples.sh`.

## nativeffi pack: `examples/nativeffi_pack/`

Dedicated native-FFI demos, including deliberate-fault isolation tests on
both platforms; catalogued in `cube_native_ffi.md`. Run them via
`BCVM_ALLOW_FFI=1 bash tools/test_nativeffi_pack.sh`.

If you add a new hostcall, prefer adding a dedicated example demonstrating
its usage, and wire it into one of the scripts above.
