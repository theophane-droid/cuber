# System Procedures (reserved Proc IDs)

Proc IDs **0–99** are reserved for system-level behavior. They *can* be modified
in bytecode (via `PROCSET` / `PROCDEL`), but doing so may break the runtime.

This project uses the following reserved IDs:

## PROC 0 — main entrypoint

- **Meaning:** The initial bytecode loaded by the runner.
- **Runtime behavior:** the VM automatically registers PROC `0` to point to
  offset `0` in the initially loaded bytecode.
- **Why:** lets any module reliably `CALLP 0` as “main”.

## PROC 1 — agent poll loop

- **Meaning:** the “communication” loop for a compiled agent.
- **Expected behavior:** connects to the management server and performs a
  `POLL` every ~2 seconds.

## PROC 2 — print hook

- **Meaning:** overrides the behavior of `print()`.

### Semantics

- If PROC `2` **is not defined**, `print(...)` writes to **stdout** (default).
- If PROC `2` **is defined**, `print(...)` becomes a **fire‑and‑forget call**
  to PROC `2` with **exactly one argument**:
  - a single **string** containing the fully rendered line, including the
    trailing `\n`.

### Recursion / safety

To avoid infinite recursion, the VM disables the hook while PROC `2` is
executing (so any `print()` inside PROC `2` goes to stdout).
