# Étendre la VM : opcodes & host calls

## Ajouter un host call

1. Définir un ID dans `host.h` (enum).
2. Implémenter dans `host.c`/`host_ffi.c`.
3. Brancher dans `host_call()` (switch).
4. Gérer : pop args, validations, appels platform, push du retour, `value_free`.
5. Documenter dans `host_api.md` / `ffi.md`.

## Ajouter un opcode

1. Déclarer le code dans `vm_exec.c` (switch principal).
2. Définir le format d’opérandes (immédiats, index de pool…).
3. Vérifier under/overflow de pile → `BCERR_STACK_*`.
4. Utiliser `value_copy`/`value_free` pour les strings.
5. Ajouter un test (`tests/tests.c`).

## Garder un binaire petit

- Helpers `static` (GC au link).
- Pas de RTTI/exceptions (C pur).
- `-Os`, `--gc-sections`, `strip`.
- Libffi dynamique : binaire plus petit (statique : ajoutez GC & options du linker).

## Où brancher ? (schéma)

```mermaid
flowchart TD
  New[New Feature] --> Decide{Opcode ou Host ?}
  Decide -- OS/IO --> HostC[host.c]
  Decide -- Appel natif dyn. --> HostFFI[host_ffi.c]
  Decide -- Pur VM --> VMExec[vm_exec.c]
  HostFFI --> FfiTypes[ffi_types.c]
  HostFFI --> Syslib[syslib.c/h]
  HostC --> Platform[platform_*]
```
