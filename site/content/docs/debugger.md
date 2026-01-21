---
title: "Debugger runtime (Python)"
---


Le projet inclut un débeugueur runtime : `tools/bcdbg_rt.py`.

Objectifs :
- step/run sur la VM
- appeler des hostcalls manuellement (pour tester/diagnostiquer)
- dump mémoire (handles MEM)
- afficher en continu `last_error` VM et `FFI_LAST_ERR` (Windows: `GetLastError()`)

## Build (Debug)

Le debugger s’appuie sur une lib partagée construite uniquement en Debug : `bcvm_shared`.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBCVM_ENABLE_DEBUG_API=ON
cmake --build build -j
```

## Utilisation

```bash
python3 tools/bcdbg_rt.py examples/arith.bc --build-dir build
```

### Commandes

- `:s` step (1 instruction)
- `:r [N]` run (jusqu’à HALT / erreur, optionnellement N steps)
- `:k [N]` affiche le haut de stack (N valeurs)
- `:h HOSTNAME [args...]` appelle un hostcall (ex: `:h TIME_MS`)
- `:m HANDLE OFF LEN` dump mémoire (`MEM_READ`) en hexdump
- `:q` quitter

Tout le reste est exécuté en Python (avec accès à `rt` et `struct(...)`).

### Exemples

```text
:h TIME_MS
:h MEM_NEW 32
:m 1 0 32
```

### Structs (dans le REPL)

```python
HDR = struct("""
HDR le pack=1:
  magic u32
  ver   u16
""")
h = HDR.new()
HDR.zero(h)
HDR.set(h, "magic", 0x41424344)
HDR.get(h, "magic")
HDR.addr(h, "magic")
```

## Notes Windows

Pour afficher `GetLastError()`, le prompt appelle `HOST_FFI_LAST_ERR`.
Assurez-vous que la policy FFI est activée si vous l’utilisez.
