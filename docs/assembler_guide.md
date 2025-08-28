# Guide Assembleur mbc

## Principes

- **Pile** d’évaluation : toutes les opérations consomment/produisent des valeurs.
- **Constantes** : l’assembleur maintient des pools (int/float/string).
- **Host** : `HOST <NAME> argc` où `NAME` est un alias mappé vers un ID (`host.h`).
- **FFI** : mêmes mnémoniques, voir `ffi.md`.

## Syntaxe

- Commentaires : `;` jusqu’à fin de ligne.
- Littéraux : `PUSHI #123`, `PUSHS "abc"`.
- Accès globals : `STOREG 1`, `LOADG 1`.
- `HALT` termine le programme.

## Chaînage d’appels

- Réutilisez la signature FFI si identique, sinon : `FFI_SIG_BEGIN`, `PARAM`, `RET`.
- Pour le non‑FFI, utilisez des `HOST` successifs (ex. `PRINT`, `STRLEN`).

## Mémoire

- `PTR_ALLOC` → buffer, `FFI_MEM_WRITE` → remplir, passer le pointeur, `FFI_MEM_READ` → lire, `PTR_FREE` → libérer.

## Bonnes pratiques

- Vérifier les retours (`handle`/`funcptr`/`rc`) ≠ 0/NULL.
- Conserver des handles en `globals`.
- Compiler avec `-Os`, `--gc-sections`, `strip`.
