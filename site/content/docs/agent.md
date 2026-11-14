---
title: "The bytecode agent"
---


The agent is a **bytecode program**, not a compiled-in feature. It turns a
deployed `cuber` runner into a remotely-controlled shell that:

1. connects to the management server and announces itself,
2. polls for pending jobs,
3. imports each job as a procedure, runs it,
4. streams everything the job prints back to the operator,
5. reports completion, unloads the job, repeats.

Because it is bytecode, the whole behavior (poll interval, protocol,
endpoint, retry policy, capabilities) is editable without touching C, and
it can be recompiled per exercise. The reference implementation is
`agents/cube_agent.cube` (CUBE source).

## Wire protocol (TCP, line-oriented)

Agent -> Server:

| line | meaning |
|---|---|
| `HELLO <platform>\n` | sent once after connect (`linux` / `windows`) |
| `POLL\n` | request the next job |
| `OUT <hex_utf8>\n` | a line printed by the running job (hex-encoded UTF-8) |
| `DONE\n` | the current job finished |

Server -> Agent, in response to `POLL`:

| reply | meaning |
|---|---|
| `NOOP\n` | nothing to do |
| `JOB <arghex> <arghex> ...\n` | optional header: runtime argv for the next job |
| `<bc_hex>\n` | a bytecode module blob (hex); anything besides `NOOP` (or a `JOB` header) is treated as bytecode hex |

The agent transmits `DONE` even when the job errors out (it uses the
non-raising `calltry` builtin), so the operator console never hangs on a
failed job.

## Agent-side conventions (proc ids, globals)

The agent relies on the namespace rules from `system_procs.md`:

| slot | use |
|---|---|
| PROC 2 | print hook, forwards job output to the server as `OUT` lines |
| PROC 101 | one poll cycle |
| PROC 250 | import target for job modules |
| proc ids 300+ | the agent's own functions (`--proc-id-base 300`, the compiler default) |
| globals 128+ | the agent's own global slots (`--globals-base 128`) |

Job modules compiled by the server use proc ids 3000+ / helpers 6000+ and global
slots 0-127, and the agent clears proc ids 3000-64999 with `PROC_CLEAR` after
every job. The result: **jobs can never collide with, or crash, the agent**;
even a job that raises, halts, or fault-keeps running.

## Building and running an agent

```sh
# edit SERVER_HOST / SERVER_PORT at the top of the source, then:
python3 tools/cube_lang.py agents/cube_agent.cube -o agents/cube_agent.bc --globals-base 128
./build/cuber -n agents/cube_agent.bc
```

`--globals-base 128` is NOT optional: server-dispatched job modules are
compiled into globals starting at 0, and an agent built at base 0 would let
every job overwrite its own state (it registers fine, then silently never
runs a job).

The baked host/port can be overridden at launch with trailing arguments -
no recompilation needed to retarget the agent:

```sh
./build/cuber -n agents/cube_agent.bc 10.0.0.5 9002   # [host] [port]
```

Flags: `-n` allows networking (required). Add `-p` if you want to run jobs
that use the PROCESS hostcalls. The agent enables FS itself at runtime via
its starting `config.set("POLY","FS",1)`; adjust the `FSRT` jail root in the
source as needed (`/` by default).

Runtime policy can also be changed remotely *from inside the VM*: that is
exactly what the management console's `fs on [root]` / `fs off` builtins do
(they send `config.set("POLY","FS",...)` bytecode to the agent).

## Job execution flow (proc 101)

```
loop forever:
  connect if needed (retry), HELLO once
  send POLL
  read whatever arrived, split by lines
  for each line:
    NOOP            -> ignore
    JOB <hex>...    -> ARGS_SET_HEX (set runtime argv for the next job)
    <bc hex>        -> PROC_IMPORT to proc id 250
                       calltry(250)            # never raises
                       PROC_CLEAR 3000..64999  # unload the job
                       ARGS_SET_HEX 0          # wipe job args
                       send DONE
  sleep 200ms
```

## Server-side agent builtins

The console's convenience commands (`pwd`, `cd`, `ls`, `upload`, `download`,
`fs on|off`, `cat`, `grep`, `id`, `uptime`, `netstat`, `modules`, `dns`,
`ad`, `ldap`, `vm`) are templates under `agents/builtins/<platform>/*.cube`, compiled
on the fly into jobs with the same job namespace (proc ids 3000+). They use the
plain hostcalls (`CWD`, `CHDIR`, `DIR_LIST`, `FILE_WRITE`, `FILE_READ`,
`config.set`) and, for the recon builtins, the FFI layer (`netapi32`,
`libldap`, libc sockets) - still zero fork. Adding a new operator builtin
means adding one `.cube` file per platform and one CLI method in
`server/cube_server.py`; nothing changes in the agent or the engine.

## CUBE execution model (agent keeps its bytecode interpreter only)

Operators dispatch CUBE sources (`runbc payload.cube`) as if the agent
understood them directly; in reality the **server compiles CUBE in-process**
(its own `tools/cube_lang.py`) and only bytecode ever crosses the wire to
the agent. Consequences:

- the target keeps exactly one language: bytecode - no compiler, no
  Python, no disk artifacts on the implant side,
- syntax and semantic errors are reported to the operator with their
  source location (`line/col`), before anything is sent to the agent,
- the compile step enforces the job namespace (proc ids 3000+, globals
  base 0) so a job can never collide with the agent's own slots,
- when attached through the operator client (`cube_client.py`), the
  CUBE file only needs to exist on the operator's machine: the client
  pushes it to the server first (see `docs/management_server.md`).

## Runtime userland hooks

Any job can redirect the agent's own `ffi.call` targets to a bytecode proc
at runtime (`hook.install(handle, proc_id)`), rewire arguments or results,
chain to the real function via its `__orig.<name>` alias, and remove the
hook later (`hook.remove`). Classic uses: Sleep self-encryption during the
wait (sleep obfuscation), deny-and-log `CreateRemoteThread`, or silent
instrumentation of any API the payload calls - no LD_PRELOAD and nothing
modified on disk. The console's `vm hooks` lists what is
installed on a live beacon. See `docs/host_api.md` (HOOK_INSTALL) and
`examples/lang_v1_hook_*.cube`.

## Download framing

File contents are transferred over the OUT channel with a sentinel prefix:

```
__BINHEX__<hex>
```

The server intercepts these frames (they are not printed) and writes the
decoded bytes to the operator-requested local path.

## Long-run reliability (beacon guarantees)

The agent is designed to run for days. The guarantees below are enforced by
`tools/test_beacon_soak.py`, a 4-minute chaos soak (silent closes, protocol
garbage floods, socket churn) with the agent at a 20 ms poll:

- **No socket-handle leak.** The engine socket table is fixed at 64 slots;
  every reconnect path closes the old handle first (`NET_CLOSE` in
  `_reset_conn`). Without this an agent would silently lose connectivity
  after 64 server restarts/network flaps - alive but permanently mute,
  invisible as a crash.
- **No per-cycle or per-job memory leak.** The engine frees hostcall
  argument values after the call (`host_call` in `src/host.c`) - every
  `host()` with a fresh string/bytes argument used to leak one reference.
  Each job runs inside its own `MEM_SCOPE_PUSH`/`MEM_SCOPE_POP` pair, so
  the mem handles a job allocates are fully released on completion.
- **A hung server or blackholed path never wedges the agent.** The engine
  recv is blocking; the agent gates every read behind `NET_POLL` with a
  bounded timeout (5 s) and reconnects on expiry.
- **Bounded buffers**, whatever the peer does: rx 256 KiB without a
  newline is dropped (protocol violation), the beacon outbox caps at
  1 MiB, link-mode child records cap at 2 MiB, a single cycle reads at
  most 64 chunks.
- **Elapsed-memory acceptance**: RSS stays flat (± GC noise) after the
  one-time VM warmup; fds stay constant across hundreds of reconnects.

Measured reference (240 s, ~9200 cycles, 387 jobs, 291 reconnects,
247 silent closes, 42 garbage floods): `VERDICT: PASS`, rss_delta +132 kB,
fds_delta 0.

## Testing

The full stack (server, agent, console I/O, file transfer) is exercised by:

```sh
python3 tools/test_cube_e2e.py
```

It spawns a real server + agent, drives the console API, and asserts results
for `pwd`, `cd`, `upload`, `download`, and `ls`.

The long-duration guarantees above are re-checked by:

```sh
python3 tools/test_beacon_soak.py        # ~4 min, exit 0 = PASS
```
