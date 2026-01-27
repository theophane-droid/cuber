# Management server

The management server (`server/taramis_server.py`) provides an interactive CLI to control multiple agents.

## Start

```bash
python3 server/taramis_server.py --host 0.0.0.0 --port 9001
```

Run an agent (example):

```bash
./build/mbc -n agents/taramis_agent.bc
```

## CLI basics

- `agents` — list connected agents
- `use <id>` — enter an agent session
- `back` — leave the agent session

## Running bytecode

- `runbc <path.bc|path.tlg> [args...]` — run in foreground
- `bgbc <path.bc|path.tlg> [args...]` — queue in background

Positional arguments are exposed to the running module via hostcalls:

- `host("ARGC") -> int`
- `host("ARGV", i) -> string`
- `host("ARGV_INT", i, default) -> int`

When a `.tlg` path is provided, the server compiles it on the fly using:

```bash
python3 tools/taramis_lang.py <file.tlg> -o <temp.bc>
```

## Builtins (pwd/cd/ls/upload/download)

These commands are compiled on the fly from templates under:

- `agents/builtins/linux/`
- `agents/builtins/win/`

The server chooses the template directory based on the agent's `HELLO <platform>` line (sent once after connection).

Builtins use VM hostcalls (see `docs/host_api.md`):

- `pwd` uses `CWD`
- `cd` uses `CHDIR`
- `ls` uses `DIR_LIST`
- `upload` uses `FILE_WRITE`
- `download` uses `FILE_READ`

### download framing

`download` transfers bytes by having the bytecode print a single line prefixed with:

```
__BINHEX__<hex>
```

The server consumes this frame and writes the decoded bytes to the requested local path (the frame is not printed).

## Autocomplete

The CLI provides basic tab completion for:

- `.bc` / `.tlg` paths in `runbc` / `bgbc`
- local paths in `upload` and `download` (destination)
