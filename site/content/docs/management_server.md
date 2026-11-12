---
title: "Management server"
---


The management server (`server/taramis_server.py`) is the operator console:
it accepts connections from any number of agents and provides an interactive
CLI to run bytecode on them.

## Start

```sh
python3 server/taramis_server.py --host 0.0.0.0 --port 9001
```

Each connecting agent appears with an incremental id and the platform it
announces (`HELLO linux` / `HELLO windows`).

## CLI basics

- `agents` — list connected agents (the current session is marked `*`)
- `use [id]` — enter an agent session (`use` alone picks the first agent)
- `back` — leave the session
- `jobs` — list the session's jobs (color-coded by state)
- `fg <job_id>` — stream job output until it completes (prints elapsed time,
  and stops instead of hanging if the agent disconnects mid-follow)
- `last` — re-run the previous dispatching command verbatim
- `exit` — quit (EOF / Ctrl-D also quits)

### Console conveniences

- **readline** line editing with persistent history (`~/.taramis_history`)
  when stdin is a terminal.
- **An empty line repeats the last command** — handy for poll-style jobs.
- **Unknown commands get a "did you mean" hint** instead of a flat error.
- **Colored output** (agent line, job states, errors) — automatically disabled
  when stdout is not a terminal or `NO_COLOR` is set.
- The prompt shows the selected agent and its platform:
  `taramis(1·linux)>`.

## Running bytecode

- `runbc <module> [args...]` — send a module and follow its output
- `bgbc <module> [args...]` — send in background (`fg <id>` to follow later)

`<module>` accepts, in resolution order:

1. a file path as given (`.bc`, `.tlg`, `.mbc1`)
2. a local path with an implied extension (`sysinfo` -> `./sysinfo.bc`)
3. a bare **wrappers/** name (`runbc sysinfo`, `runbc fs_list /etc`)

TAB-completion offers wrapper names and local module paths. Positional
arguments are forwarded to the running module and are readable through
`ARGC` / `ARGV` / `ARGV_INT` (or the MBC1 `args.*` pseudo-module).

When a `.tlg`/`.mbc1` path is given, the server compiles it on the fly
**into the job namespace** (`--pid-base 3000 --helper-base 6000`, globals
base 0), so imported modules are isolated from the agent's own procedure
and global slots (see `docs/agent.md`, `docs/system_procs.md`).

When you send a pre-compiled `.bc`, compile it with the same flags or with
the `wrappers/build.sh` script; the "Gotcha" is pid collisions with the
agent (documented in `system_procs.md`).

Every job prints a one-line header (`[job 3] sysinfo /etc ...`) and the
foreground commands end with a completion marker including the elapsed
time (`[job 3 done in 0.4s]`).

## Builtins (pwd/cd/ls/upload/download/fs)

These commands compile templates on the fly from:

- `agents/builtins/linux/`
- `agents/builtins/win/`

The template directory is chosen from the agent platform. Templates are
plain MBC1 sources with `__PLACEHOLDER__` tokens (e.g. `__PATH__`,
`__DATA_HEX__`).

| command | effect |
|---|---|
| `pwd` | print agent working directory |
| `cd <path>` | change agent working directory |
| `ls [path]` | list a directory on the agent |
| `upload <local> <remote>` | send a local file to the agent |
| `download <remote> <local>` | fetch a file from the agent (via `__BINHEX__` framing) |
| `fs on [root]` / `fs off` | toggle agent filesystem policy at runtime (sets a policy `FSRT` jail when a root is given) |

Paths may be quoted; both `upload` and `download` parse their arguments
with shell-like rules.

## Autocomplete

The CLI provides tab completion for `.bc`/`.tlg` paths in `runbc`/`bgbc` and
for local paths in `upload`/`download`.

## Multiple agents

All agents stay connected simultaneously; `use <id>` switches the console
target. Jobs are queued per agent; output from any session's background jobs
is printed opportunistically while you are in that session.

## Notes

- The console blocks in `fg` until the job reports `DONE`; the agent always
  sends `DONE` (even for failing jobs) so a crashed job never wedges the
  console (see `agent.md`).
- For quick local testing of the whole stack (including file transfers),
  run `python3 tools/test_taramis_e2e.py`.
