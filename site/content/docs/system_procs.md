---
title: "System procedures and proc-ID namespaces"
---


Procedure IDs (proc ids) are a flat 16-bit space shared by every module in a
running VM. BCVM reserves ranges and the MBC1 compiler enforces the
namespace by relocating auto-assigned ids (see `--proc-id-base`).

## Standard ranges

| Range | Owner | Notes |
|---|---|---|
| 0-99 | system | PROCSET warns when writing this range |
| 100-299 | management agent | the agent's poller and import slots |
| 300-2999 | host/base program functions | mbc1 default `--proc-id-base 300` |
| 3000-64999 | dynamically imported job modules | server compiles `.tlg` jobs with `--proc-id-base 3000` |
| 30000-64999 | user-explicit `proc_NNN` ids | free for hand-named procedures |
| 6000-64999 (helpers) | job-module compiler helpers | `--helper-base 6000` for jobs |
| 65000+ (helpers) | host-program compiler helpers | default base |

`PROC_CLEAR(min,max)` (hostcall) deletes whole ranges; the standard agent
clears 3000-64999 after every job, which both frees slots and releases
module-owned bytecodes.

## System procedures (0-99)

They *can* be redefined in bytecode (with a warning), but doing so can break
the runtime.

### PROC 0 — main entrypoint

- The runner automatically registers PROC `0` at offset 0 of the initially
  loaded bytecode, so any module can reliably `CALLP 0` as "main".

### PROC 2 — print hook

- If PROC `2` is **not defined**, `print(...)` writes to **stdout**.
- If PROC `2` **is defined**, `print(...)` becomes a **fire-and-forget call**
  to PROC `2` with exactly one argument: the fully rendered line, including
  the trailing `\n`, as a string.
- The executing PROC 2's OWN prints go to stdout (recursion guard via a
  call-depth counter).

### PROC 1 — embedded bootstrap (runner-provided)

- `mbc --program payload.bc` (and the embedded-payload build mode) imports the
  payload as PROC `1` (argc 0); the built-in bootstrap calls it and halts.
- Programs that implement their own supervision (like the management agent)
  are free to keep 100+ for their own loop:
  the shipped agent uses PROC `101` as its poll cycle and PROC `250` as the
  import slot for jobs.

## Management agent convention (100-299)

`agents/taramis_agent.tlg` uses:

| proc id | role |
|---|---|
| 2 | print hook (streams output to the operator) |
| 101 | one poll cycle (connect/HELLO/POLL/parse/run/DONE/unload) |
| 250 | imported job module entry |
| 300+ | the agent's own helper functions (`--proc-id-base 300` default) |

Job modules compiled by the management server use `--proc-id-base 3000` and
`--helper-base 6000` (and globals slots 0-127) so they can never collide
with the agent's own procedures or globals.
