# Guide Assembleur mbc

## Principes

- **Pile** d’évaluation : toutes les opérations consomment/produisent des valeurs.
- **Constantes** : l’assembleur maintient des pools (int/float/string).
- **Host** : `HOST <NAME> argc` où `NAME` est un alias mappé vers un ID (`host.h`).

## Syntaxe

- Commentaires : `;` jusqu’à fin de ligne.
- Littéraux : `PUSHI #123`, `PUSHS "abc"`.
- Accès globals : `STOREG 1`, `LOADG 1`.
- `HALT` termine le programme.

## Bonnes pratiques

- Vérifier les retours (`handle`/`funcptr`/`rc`) ≠ 0/NULL.
- Conserver des handles en `globals`.
- Compiler avec `-Os`, `--gc-sections`, `strip`.
## Données binaires (BYTES)

- Utilisez `HOST FILE_READ`/`HOST NET_RECV`/`HOST HTTP_REQUEST` pour obtenir des `bytes`.
- `HOST PRINT` affiche les bytes en brut (utile pour HTTP); pour debug hex, utilisez `value_print` côté C.
