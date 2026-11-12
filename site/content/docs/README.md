---
title: "Documentation index"
---


All BCVM documentation lives here, in English.

## Suggested reading order

1. `quickstart.md` — build and run your first bytecode / MBC1 program.
2. `architecture.md` — how the VM is layered and what keeps it stable.
3. `bytecode.md` and `assembler.md` — the wire format and its assembly form.
4. `mbc1_guide.md` — the high-level authoring language (recommended).
5. `host_api.md` — the syscall-like hostcall surface.
6. `agent.md` + `management_server.md` — remote control of deployed runners.
7. `security_policy.md` — what a runner is allowed to do, and how to change it at runtime.

## Reference

| Area | Documents |
|---|---|
| Building | `quickstart.md`, `build_and_linking.md`, `embedded_payload.md` |
| Bytecode | `bytecode.md`, `assembler.md`, `errors.md`, `system_procs.md` |
| Language | `mbc1_guide.md`, `mbc1_language.md`, `mbc1_structs.md` |
| Native interop | `mbc1_native_ffi.md`, `memory_layer.md` |
| Host API | `host_api.md`, `security_policy.md` |
| Remote control | `agent.md`, `management_server.md` |
| Embedding & dev | `bcvm_lib.md`, `extending_vm.md`, `debugger.md` |
| Tour | `examples.md` |

## Render as a website (Hugo)

```sh
make docs         # tools/sync_docs.sh + hugo build into site/public
make docs-serve   # live preview
```

Manual equivalent:

```sh
./tools/sync_docs.sh
hugo -s site -d public
```
