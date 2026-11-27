---
title: "Execution policy & security"
---


BCVM ships in **lab posture**: every capability (network, process exec, native
FFI, filesystem) is ON by default and the step budget is unlimited. This is a
purple-team exercise engine that an operator runs deliberately - an agent that
dies after 100 instructions or cannot open a socket misses the point.

Restrictions still exist for embedding the VM in higher-risk contexts (plugins,
automation, sandboxed rendering): every capability can be turned OFF with the
same variables, and a step budget can be set at will.

## Policy options

Policy is defined in `policy.c` and can be loaded from environment/CLI.

Common flags:

- `allow_process`: enables `HOST_PROC_*`
- `allow_network`: enables `HOST_NET_*`, `HOST_HTTP_REQUEST`, `HOST_WS_*`
- `restrict_loopback_only`: if enabled, networking is limited to `127.0.0.1` and `::1`
- `allow_fs`: enables file I/O host calls (`HOST_FILE_*`)
- `fs_root`: optional chroot-like root for file accesses
- `allow_insecure_tls`: allows HTTPS without certificate verification (use with care; with the libcurl
  backend this maps to `CURLOPT_SSL_VERIFYPEER=0`/`CURLOPT_SSL_VERIFYHOST=0`, with the Windows
  WinHTTP backend to the request security flags
  `SECURITY_FLAG_IGNORE_UNKNOWN_CA|IGNORE_CERT_CN_INVALID|IGNORE_CERT_DATE_INVALID`)
- `max_steps`: max VM opcode steps before aborting

## Enable/disable policies (runner)

### Environment variables

Every capability is **on by default**. Each variable works as a toggle:
`1`/`true`/`yes` forces it on, `0`/`false`/`no` forces it off, unset keeps the
default (on). Step budget: **0 (unlimited) is the default**.

| Policy | Env var | Default | Notes |
|---|---|---:|---|
| Network | `BCVM_ALLOW_NETWORK=1/0` | on | `HOST_NET_*`, `HOST_HTTP_REQUEST`, `HOST_WS_*` |
| Process exec | `BCVM_ALLOW_PROCESS=1/0` | on | `HOST_PROC_*` |
| Filesystem | `BCVM_ALLOW_FS=1/0` | on | `HOST_FILE_*` |
| FS root | `BCVM_FS_ROOT=/some/root` | unset | Optional chroot-like root for file accesses |
| FFI | `BCVM_ALLOW_FFI=1/0` | on | `HOST_FFI_*` |
| Insecure TLS | `BCVM_INSECURE_TLS=1/0` | on | HTTPS without certificate verification |
| Loopback-only | `BCVM_LOOPBACK_ONLY=1` | off | Lock networking to `127.0.0.1`/`::1`/`localhost` |
| Max steps | `BCVM_MAX_STEPS=N` (0 = unlimited) | 0 | Instruction budget for the whole run |
| Max stack | `BCVM_MAX_STACK=2048` | 1024 | VM stack limit |

### CLI flags (cuber runner)

The `cuber` runner also supports a few flags:

- `-n`, `-p` : accepted for compatibility (capabilities are on by default)
- `-s STEPS` : step budget for the whole run (`-s 0` = unlimited, the default)

## Runtime tuning via CFG_SET (inside the VM)

BCVM exposes a small **typed config store** reachable from bytecode via opcodes:
`CFG_SET`, `CFG_GET`, `CFG_HAS`, `CFG_DEL`.

When the category is `POLY`, the VM also applies the value to the live `Policy` struct,
so hostcall permission checks reflect changes immediately.

### Policy config keys

Category `POLY` (ASCII `"POLY"`, hex `0x504F4C59`):

| Policy field | Key (ASCII) | Hex | Value |
|---|---:|---:|---|
| `allow_network` | `"NET "` | `0x4E455420` | truthy/falsey |
| `allow_process` | `"PROC"` | `0x50524F43` | truthy/falsey |
| `allow_fs` | `"FS  "` | `0x46532020` | truthy/falsey |
| `fs_root` | `"FSRT"` | `0x46535254` | string path |
| `allow_insecure_tls` | `"TLSI"` | `0x544C5349` | truthy/falsey |
| `restrict_loopback_only` | `"LOOP"` | `0x4C4F4F50` | truthy/falsey |
| `max_steps` | `"STEP"` | `0x53544550` | int |
| `max_stack` | `"STAK"` | `0x5354414B` | int |

Notes:
- Internally keys are **FourCC** (4 characters). Some include trailing spaces (`"NET "`, `"FS  "`).
- The `cube_lang` compiler accepts shorter string literals (1-4 chars) and right-pads them with spaces,
  so `config.set("POLY", "FS", 1)` is equivalent to `config.set("POLY", "FS  ", 1)`.
- Values are typed (`int`, `bool`, `float`, `string`). Truthiness follows the VM rules.

### NOFAIL (disable fail-fast)

By default, the VM is **fail-fast**: on an error, execution stops.

You can disable fail-fast by setting:

- Category `VMRT` (ASCII `"VMRT"`, hex `0x564D5254`)
- Key `NOFL` (ASCII `"NOFL"`, hex `0x4E4F464C`)
- Value: truthy enables **NOFAIL** (errors are reflected in `GETERR`, execution continues)

See `examples/errors_nofail.cube`.

## Filesystem jail (`fs_root` / `FSRT`)

When a jail root is set, every path passed to a filesystem hostcall is
resolved and checked against the root prefix (`FS_PATH` when rejected).

- Paths that **exist** are validated through their real path.
- Paths that do **not** exist yet (writing new files) are validated through
  their **parent directory**, so creating files inside the jail works.
- On Windows the comparison is case-insensitive and accepts both separators.

## Memory layer notes

The managed memory layer (BYTES/MEM) does not allow arbitrary pointer dereference.
All mutation and reads happen through VM-owned buffers and handles, which helps keep the runtime safe.

See `memory_layer.md`.
