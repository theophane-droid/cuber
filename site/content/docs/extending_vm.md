---
title: "Extending the VM (opcodes & host calls)"
---


The usual workflow for extending BCVM.

## Add a new host call

The hostcall registry is generated from a single X-macro list:

1. Add the entry in `include/bcvm_ref.h` (`BCVM_HOSTCALL_LIST`): `X(HOST_MY_CALL, <id>)`.
   - Python tools pick it up automatically via `tools/refparse.py`
     (assembler names, CUBE `host(...)` names, disassembler).
2. Implement the handler as `int host_my_call(struct VM*, int argc, struct Value* args)` in the `src/host_*.c` file matching its domain (mem/net/fs/proc/text/ffi/introspection; declare it in `src/host_internal.h`).
3. Wire it in the dispatch switch inside `host_call()`.
4. If it maps to a CUBE pseudo-module, add it to the `_MOD_HOSTCALLS`
   table in `tools/cubelib/cube_common.py`.
5. Document it in `docs/host_api.md`.

### Conventions

- Arguments are popped from the VM stack in call order (first pushed = args[0]).
- Use the `expect_*` helpers to validate types.
- Return values are pushed back (usually a single value).
- Decide the error channel: state verification errors usually raise
  (`return -1`); supervision-friendly primitives report failure *values* on
  purpose (`NET_*_TRY`, `FFI_CALL`); see `errors.md`.
- Respect the policy layer (see the `check_policy_*` helpers).

## Add an opcode

1. Define the opcode byte + operand size in `include/bcvm_ref.h` (`BCVM_OPCODE_LIST`).
2. Implement it in the dispatch switch of `vm_step_once()` (`src/vm_core.c`).
3. Guard every operand read with a bounds check that raises the right
   `BcErr` code; never let an opcode crash the process.
4. Add an example under `examples/`.

## Backward compatibility

The `.bc` format is versioned. If you change the file format, bump the
version and keep the loader strict.

## Extending the agent

The management agent is pure bytecode, extending it never requires VM
changes: edit `agents/cube_agent.cube`, recompile with
`--globals-base 128`, and swap the `.bc` (see `agent.md`).
