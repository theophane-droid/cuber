# mbc / bcvm — Documentation

_Date : 2025-08-28_

Ce dépôt documente **bcvm**, une machine virtuelle compacte pour exécuter un bytecode portable (**.bc**) avec un **host layer** optionnel (I/O, réseau, fichiers, processus, regex) et un host layer optionnel (I/O, réseau, fichiers, processus, HTTP, WebSocket). Vous trouverez :
- `architecture.md` : conception et exécution.
- `bytecode.md` : format du fichier `.bc` et opcodes connus.
- `host_api.md` : appels hôtes standards (PRINT, NET, FS, PROC, REGEX, …).- `assembler_guide.md` : écrire de l’assembleur mbc (.mbca).
- `build_and_linking.md` : build, CMake, libcurl.
- `security_policy.md` : politique d’exécution et options.
- `extending_vm.md` : ajouter des opcodes et des host calls.
- `examples.md` : programmes exemples prêts à copier.

## TL;DR

- **VM** : pile bornée, registres globaux, pools de constantes, exécution par boucle d’opcodes.
- **Bytecode** : en-tête fixe, pools (`int/float/string`), section code LE (little‑endian).
- **Host** : appels vers OS (réseau, fichiers, processus…), contrôlés par **Policy**.- **Sécurité** : `allow_*`, `restrict_loopback_only`, `fs_root`, `max_steps`.

## Arborescence (suggestion)

```
include/            # headers publics (bcvm.h, ...)
src/
  bytecode.c        # chargeur .bc
  value.c           # Value/BcString
  vm_core.c         # création/destruction VM
  vm_exec.c         # boucle/opcodes
  vm_internal.h     # helpers internes
  host.c            # host calls
  util.c            # utilitaires
  policy.c          # Policy et enforcement
  main.c            # binaire bcvm (CLI)
tests/
  tests.c
```

## Démarrage rapide

1. Lisez `build_and_linking.md` et compilez `bcvm`.
2. Exécutez un `.bc` : `./bcvm program.bc` (options CLI dans `security_policy.md`).

> Besoin d’ajouter un opcode ou un host call ? Voir `extending_vm.md`.
