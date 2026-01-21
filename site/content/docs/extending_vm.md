---
title: "Extending the VM (opcodes & host calls)"
---


This document describes the usual workflow to extend BCVM.

## Add a new host call

1. Add a new ID in `include/host.h`.
2. Implement a `host_*` function in `src/host.c`.
3. Wire it in the `switch` inside `host_call()`.
4. Add the name->ID mapping in `tools/bcasm.py` (the `HOST` dict) so `.bcasm` can use it by name.
5. Document it in `docs/host_api.md`.

### Conventions

- Arguments are popped from the VM stack in call order.
- Use `expect_*` helpers to validate types.
- Return values are pushed back to the VM stack (usually a single value).

## Add an opcode

1. Define the opcode value in `include/bytecode.h`.
2. Update `tools/bcasm.py` (`OP` mapping).
3. Implement the opcode in the VM executor (search for the opcode switch).
4. Add an example in `examples/`.

## Backward compatibility

The `.bc` format is versioned. If you change the file format, bump the version and keep the loader strict.
