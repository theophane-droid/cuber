# Changelog

Ce fichier résume les évolutions apportées au projet CUBER (moteur BCVM) pendant cette itération.

> **Renommage** : le projet s'appelle désormais **CUBER** (binaire `cuber`), et le
> langage s'appelle **CUBE**, extension `.cube`, compilateur `tools/cube_lang.py`
> (anciens noms : `MBC1` puis `TLG`/`.tlg`). Les anciennes entrées de ce fichier
> gardent les noms historiques d'avant ces renommages.

## Ajouts majeurs

### HTTP via WinHTTP (Windows, sans libcurl)
- Nouveau backend WinHTTP natif pour les hostcalls HTTP (`src/host_http_win.c`) :
  `HOST_HTTP_REQUEST` fonctionne sur les builds Windows **sans curl**, via la
  DLL système `winhttp.dll` (aucune dépendance externe).
- Option CMake `BCVM_ENABLE_WINHTTP` (défaut : ON si `_WIN32` et curl OFF ;
  curl garde la priorité si les deux sont ON). Sémantique identique au
  backend curl : URL complète, méthode, body, en-têtes, policy insecure-TLS
  (miroir des flags `SECURITY_FLAG_IGNORE_*`), timeouts ~10/10/10/30 s.
- Le profil `small` garde le HTTPS gratuitement : le runner Windows sans curl
  passe de ~94 Ko (TCP seul) à ~86 Ko **avec** HTTP/HTTPS (import winhttp).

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

### Native-FFI : refactor + règles + pack
- Ajout de la clé de policy `config.set("POLY","FFI ",1)` côté VM (mirroring dans policy).
- Split : le système Native-FFI est déplacé dans `tools/mbc1lib/nativeffi.py`.
- Extension des wrappers auto :
  - Windows : OUT WSTR + size **en fin de signature** (ex: `QueryFullProcessImageNameW`).
  - Windows : pattern "size query then alloc" (ex: `GetTokenInformation`) → retourne `bytes`.
  - Windows : `ReadProcessMemory` → wrapper auto qui retourne `bytes`.
  - Fallback `raw` : conversion automatique des IN strings (LPCWSTR/const char*) si vous passez une `str`.
- Pack d'exemples : `examples/nativeffi_pack/` + doc `docs/nativeffi_pack.md`.
- Ajout d'un script de test dédié : `tools/test_nativeffi_pack.sh`, intégré à la non-régression.

## Exemples & tests
- Ajout/maintenance d'exemples mbc1 (mémoire, structs, endian, dyn import, checkpoints, native-ffi).
- Ajout de scripts de tests : `tools/test_nonregression.sh`, `tools/test_mbc1_examples.sh`, smoke-tests debugger.
