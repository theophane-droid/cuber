---
title: "Execution policy & security"
---


BCVM can be run with a policy that restricts which host features are available.
This makes it easier to embed the VM in higher-risk contexts (plugins, automation, sandboxed scripting).

## Policy options

Policy is defined in `policy.c` and can be loaded from environment/CLI.

Common flags:

- `allow_process`: enables `HOST_PROC_*`
- `allow_network`: enables `HOST_NET_*`, `HOST_HTTP_REQUEST`, `HOST_WS_*`
- `restrict_loopback_only`: if enabled, networking is limited to `127.0.0.1` and `::1`
- `allow_fs`: enables file I/O host calls (`HOST_FILE_*`)
- `fs_root`: optional chroot-like root for file accesses
- `allow_insecure_tls`: allows HTTPS without certificate verification (use with care)
- `max_steps`: max VM opcode steps before aborting

## Memory layer notes

The managed memory layer (BYTES/MEM) does not allow arbitrary pointer dereference.
All mutation and reads happen through VM-owned buffers and handles, which helps keep the runtime safe.

See `memory_layer.md`.
