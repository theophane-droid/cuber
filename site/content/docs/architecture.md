---
title: "Architecture & execution model"
---


BCVM is a small stack-based bytecode VM. The runtime is split into a few clear layers.

## Components

- **VM / interpreter** (`vm.c`, `vm_core.c`, `vm_exec.c`): stack, globals, const pools, opcode dispatch.
- **Bytecode loader** (`bytecode.c`): parses the `.bc` header, loads pools and the code section.
- **Values** (`value.c`, `bcvm.h`): tagged `Value` (NIL/BOOL/INT/FLOAT/STRING/BYTES) with refcounted strings/buffers.
- **Host layer** (`host.c`): OS primitives (print, networking, files, processes, HTTP/WebSocket) and the **BYTES/MEM** memory layer.
- **Platform layer** (`platform_posix.c` / `platform_win.c`): OS-specific implementations.
- **Policy** (`policy.c`): runtime permissions and restrictions.
- **CLI entrypoint** (`main.c`): parses args, builds VM/Host/Policy, runs `vm_execute()`.

## High-level flow

```mermaid
flowchart LR
  BC[bytecode .bc] -->|bc_load_file| VM[VM]
  subgraph Runtime
    VM -->|opcodes| Exec[vm_exec]
    VM -->|HOST id,argc| Host[host.c]
    Host --> OS[(OS)]
  end
  Policy[Policy (env/CLI)] --> VM
```

## Key data structures (simplified)

```c
typedef enum {
  VAL_NIL, VAL_BOOL, VAL_INT, VAL_FLOAT, VAL_STRING, VAL_BYTES
} ValueType;

typedef struct Value {
  ValueType type;
  union {
    int64_t   i;
    double    f;
    bool      b;
    BcString* s;
    BcBytes*  by;
  } as;
} Value;

struct VM {
  const Bytecode* bc;
  Host*   host;
  Policy* policy;
  Value   stack[BCVM_MAX_STACK];
  int     sp;
  Value   globals[BCVM_MAX_GLOBALS];
  const uint8_t* ip;
  const uint8_t* code_end;
};
```

Notes:

- The **stack** is bounded (`BCVM_MAX_STACK`, ~1024).
- **Globals** are convenient for persistent handles/objects.
- The instruction pointer (`ip`) advances byte-by-byte.

## Execution loop (overview)

1. Fetch opcode at `ip`.
2. Decode operands and validate bounds.
3. Execute: stack/global ops, const pool reads, or host call.
4. Errors are recorded as `BcErr` and can be retrieved via `GETERR`.

## Stack model

- `PUSH*` pushes a `Value`.
- Binary ops pop `rhs` then `lhs`, then push the result.
- `STOREG i` pops into `globals[i]`. `LOADG i` pushes `globals[i]`.
- `HOST <id> <argc>` pops `argc` args and may push return values.

## Managed memory (BYTES + MEM)

BCVM provides a dedicated layer for building native-compatible layouts:

- **BYTES**: immutable buffers (functional style, safe sharing)
- **MEM handles**: pinned mutable blocks with stable addresses, tracked by the runtime

See `memory_layer.md`.
