# Management Server + Agent

This repo includes a minimal management server and a polling agent.

## Build / run the VM

The runner must allow networking for the agent:

```bash
make    # or cmake build, depending on your setup
```

Run bytecode with network enabled (example flag may differ per runner):

```bash
./build/mbc -n agents/taramis_agent.bc
```

## Compile the agent (.tlg -> .bc)

```bash
python3 tools/taramis_lang.py agents/taramis_agent.tlg -o agents/taramis_agent.bc
```

## Start the server + CLI

```bash
python3 server/taramis_server.py --host 0.0.0.0 --port 9001
```

In the CLI:

- `agents` list connected agents
- `use <id>` enter an agent
- `runbc <file.bc>` send a bytecode module and wait
- `bgbc <file.bc>` send a bytecode module in background
- `jobs` list queued/running/done jobs

## Behavior when no command is queued

Agents send `POLL` every ~2 seconds. If the operator has not queued a new task,
the server replies `NOOP` and the agent executes nothing.

## Stdout capture

If the agent defines **PROC 2**, `print()` is redirected to PROC 2, which in the
provided agent forwards output to the server over the socket.

See: `docs/system_procs.md`.
