# Changelog

Ce fichier résume les évolutions apportées au projet BCVM + MBC1 pendant cette itération.

## Ajouts majeurs

### Policies, config, nofail
- Ajout d'une documentation décrivant comment activer/désactiver chaque policy via `config.set(...)`.
- Ajout du mode **NOFAIL** côté VM/guest pour continuer l'exécution malgré certaines erreurs.
- Ajout d'une couche mbc1 `config.*` ergonomique (set/get/has/delete) compilée en opcodes CFG.

### MBC1 : ergonomie générale
- Ajout de pseudo-modules compile-time : `mem.*`, `bytes.*`, `enc.*`, `ffi.*`, `proc.*`, `sys.*`.
- Normalisation des hostcalls multi-retours (`HTTP_REQUEST`) via `http.request_body` / `http.request_status`.
- Ajout de `callp(pid_literal, *args)` pour appeler facilement des procédures importées.
- Ajout d'imports dynamiques : `proc.import_file(...)` et `proc.import_http(...)`.

### Couche mémoire
- Enrichissement des opcodes / hostcalls mémoire exposés au langage : allocation, pin/unpin, promote, ptr, size, slice, read/write, fill/copy/compare/find.
- Ajout de helpers big-endian : `bytes.get_be/set_be`, `mem.get_be/set_be` (helpers internes CALLP).

### Structs, pointeurs, endian
- Ajout d'une directive compile-time `struct("""...""")` (layout C-like) : alignement, pack, arrays, nested structs.
- Génération d'API pratique : `S.size()`, `S.new()`, `S.zero(h)`, `S.off_Field()`, `S.Field(h)` / `S.Field(h,v)`, `S.addr_Field(h)`.
- Ajout de helpers pointeurs `ptr.null/add/of/from_mem`.

### Debugger runtime
- Ajout d'un debugger runtime `tools/bcdbg_rt.py` (REPL) : step/run, appels host `:h`, dump mémoire `:m`, affichage continu `last_error` + `FFI_LAST_ERR`.
- Ajout d'une API debug C (Debug-only) via une lib partagée `bcvm_shared` (ctypes-friendly).
- Ajout de smoke-tests debugger.

### Build / libcurl
- Renforcement de la politique de build : **Release** ne doit pas inclure les outils debug.
- Ajout d'un enforcement pour lier **libcurl statiquement en Release** (CMake + vérifs).
- Ajout de scripts de non-régression (Debug/Release + exemples).

### Checkpoints (rollback)
- Ajout d'un mécanisme de checkpoint/rollback pour isoler du code “qui fait n'importe quoi” :
  - sauvegarde/restauration **stack + globals + config (+ policy miroir)**.
- Exposé via hostcalls `VM_CKPT_PUSH/COMMIT/ROLLBACK` et pseudo-module mbc1 `vm.ckpt_*`.

### Native-FFI haut niveau (POC)
- Ajout d'un préprocesseur compile-time dans `tools/mbc1.py` qui accepte :
  - `lib(...)`, `abi(...)`, `typedef(...)`, `extern("<signature>", mode, bufsize)`
- POC de wrappers auto pour quelques patterns (Windows OUT WSTR + POSIX getcwd).
- Documentation : `docs/mbc1_native_ffi.md`.

## Exemples & tests
- Ajout/maintenance d'exemples mbc1 (mémoire, structs, endian, dyn import, checkpoints, native-ffi).
- Ajout de scripts de tests : `tools/test_nonregression.sh`, `tools/test_mbc1_examples.sh`, smoke-tests debugger.
