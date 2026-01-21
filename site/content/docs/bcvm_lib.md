---
title: "bcvm_lib"
---


`bcvm_lib` est la bibliothèque C qui expose la VM + les hostcalls. Le binaire `mbc`
est un simple runner construit par-dessus.

Ce document décrit :
- l’API publique (headers dans `include/`),
- le modèle d’exécution (stack/value),
- la config (CFG), policies, nofail,
- options de build (Linux/Windows, libcurl statique en Release),
- comment embarquer `bcvm_lib` dans votre propre binaire.

## API publique

Header principal : `include/bcvm.h`.

### Charger du bytecode

- `bool bc_load_file(const char* path, Bytecode* out);`
- `bool bc_load_mem(const uint8_t* buf, size_t sz, Bytecode* out);`
- `void bc_free(Bytecode* bc);`

`Bytecode` contient les pools (ints/floats/strings) + `code`.

### Créer / exécuter une VM

- `VM* vm_create(const Bytecode* bc, Host* host, Policy* policy);`
- `int vm_execute(VM* vm, int max_steps);`
- `void vm_destroy(VM* vm);`

Conventions :
- `vm_execute` retourne `0` sur arrêt “normal” (HALT), `-1` sur arrêt fatal.
- `max_steps == 0` => pas de limite.

### Procédures dynamiques (imports)

- `int vm_proc_import(VM* vm, uint16_t id, uint8_t argc, const uint8_t* bc_blob, size_t bc_len);`

Cela ajoute/écrase une procédure (pid `id`) dans la table des procs.

### Host / Policy

- `Host* host_create(void);` / `void host_destroy(Host*);`
- `Policy* policy_default(void);`
- `Policy* policy_from_env(void);`
- `void policy_destroy(Policy*);`

`policy_from_env()` lit les variables d’environnement (voir `docs/security_policy.md`).

### Erreurs

- `int bcvm_get_last_error(VM* vm);`

Le code d’erreur est un `BcErr` (voir `include/bcvm.h`).

## Types et stack

Le VM manipule des `Value` : `NIL`, `BOOL`, `INT`, `FLOAT`, `STRING`, `BYTES`.

- `STRING` et `BYTES` sont refcountés (attention à `value_copy` / `value_free`).
- La stack VM contient au plus `BCVM_MAX_STACK` entrées.

## Config store (CFG)

La VM contient un store `CFG` (cat/key en FourCC) accessible via hostcalls `CFG_SET/GET/...`.

Exemples utiles :
- `cat='VMRT' key='NOFL'` : active/désactive le mode **nofail** (continue après erreur au lieu d’arrêter).
- `cat='POLY' key='NET '|'PROC'|'FS  '` : override policy au runtime.

Voir `docs/security_policy.md` pour la liste complète.

## Build (Linux / Windows)

### Options CMake importantes

- `-DBCVM_ENABLE_CURL=ON|OFF` : hostcalls HTTP via libcurl.
- `-DBCVM_ENFORCE_STATIC_CURL_RELEASE=ON` : **force** un lien **statique** de libcurl en Release.
- `-DBCVM_ENABLE_DEBUG_API=ON` : construit `bcvm_shared` + API debug (par défaut ON en Debug, OFF sinon).

### Linux : libcurl statique en Release

En Release, si `BCVM_ENABLE_CURL=ON` et `BCVM_ENFORCE_STATIC_CURL_RELEASE=ON`, CMake utilise :
- `pkg-config --variable=libdir libcurl` pour trouver `libcurl.a`
- `pkg-config --static --libs libcurl` pour récupérer toutes les deps à lier statiquement.

Si `libcurl.a` n’est pas installé : installez le paquet “static/dev” de curl.

### Windows : libcurl statique

Recommandé : vcpkg en triplet statique.

Exemple (PowerShell) :
- `vcpkg install curl:x64-windows-static`
- configurez votre toolchain vcpkg et utilisez `-DBCVM_ENABLE_CURL=ON`.

Le Release échoue volontairement si CMake ne trouve qu’une libcurl dynamique.

## Embedding dans votre binaire

1) Liez `bcvm_lib` à votre projet.
2) Construisez un `Host` et une `Policy`.
3) Chargez un `Bytecode` et créez la VM.
4) Lancez `vm_execute`.

Pseudo-code :

```c
Bytecode bc = {0};
bc_load_file("prog.bc", &bc);
Host* h = host_create();
Policy* p = policy_from_env();
VM* vm = vm_create(&bc, h, p);
vm_execute(vm, 0);
vm_destroy(vm);
policy_destroy(p);
host_destroy(h);
bc_free(&bc);
```
