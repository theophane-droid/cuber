# Format bytecode & instructions

## Fichier `.bc`

Ordre logique :

1. **En‑tête** : `magic='BCVM'`, `version=1`, `flags` (réservé).
2. **Tailles des pools** : `n_ints`, `n_floats`, `n_strings`, `n_globals`.
3. **Pools** : `int_pool[n_ints]`, `float_pool[n_floats]`, `str_pool[n_strings]`.
4. **Section code** : `code_size` octets (LE).
5. **Endianness** : little‑endian (x86_64).

```c
typedef struct Bytecode {
    uint32_t magic;      // 'BCVM'
    uint8_t  version;    // 1
    uint8_t  flags;
    uint16_t n_ints, n_floats, n_strings, n_globals;
    uint32_t code_size;
    int64_t   *int_pool;
    double    *float_pool;
    BcString **str_pool;
    uint8_t   *code;
} Bytecode;
```

## Conventions d’assemblage

- `PUSHS "txt"` : intern "txt" dans le pool puis push.
- `PUSHI #123` : push immédiat entier.
- `LOADG i` / `STOREG i` : accès `globals[i]`.
- `HOST <ID> <argc>` : appel host (voir `host_api.md`).
- `HALT` : fin de programme.

> L’encodage exact (opcodes/opérandes) est défini dans `vm_exec.c`.

## Opcodes (extraits utilisés)

- `PUSHI <imm64>` : push `VAL_INT`.
- `PUSHS <idx|string>` : push `VAL_STRING`.
- `PUSHF <imm64>` : push `VAL_FLOAT` (si activé).
- `LOADG` / `STOREG <u16>` : globals (≤ `BCVM_MAX_GLOBALS`).
- `HOST <u16 id> <u8 argc>` : pop `argc`, push retour si présent.
- `HALT` : stop.

### Chaînes & conversions (extraits)

- `OP_CONCAT` : concatène deux `VAL_STRING`.
- `OP_TOINT` : conversion vers int (int/float/bool/string → int).

## Types de valeurs

- 0 : nil
- 1 : int
- 2 : float
- 3 : string
- 4 : bool
- 5 : bytes (buffer binaire arbitraire)


## CFG_SET / CFG_GET (typed)

La config interne de la VM stocke désormais des **Value typées** (et plus seulement des strings).

- `CFG_SET` : **pop** `cat:int` (top), `key:int`, `value:any`  
  Stack avant: `[..., value, key, cat]`
- `CFG_GET` : **pop** `cat:int` (top), `key:int` puis **push** `value:any`  
  Stack avant: `[..., key, cat]`

Les valeurs peuvent être : `nil`, `int`, `float`, `bool`, `string`, `bytes`.

### Types et codes

L’instruction `TYPE` renvoie un `int` :

| code | type |
|---:|---|
| 0 | nil |
| 1 | int |
| 2 | float |
| 3 | string |
| 4 | bool |
| 5 | bytes |

### ISTYPE

`ISTYPE` : **pop** `expected_type:int` (top) puis `value:any`, **push** `bool`.

Stack avant: `[..., value, expected_type]`

## Policy via config (cat = 'POLY')

Certaines options de `Policy` peuvent être modifiées via `CFG_SET` avec `cat='POLY' (0x504F4C59)` :

- `key='NET '` (0x4E455420) : `allow_network` (bool/int/string)
- `key='PROC'` (0x50524F43) : `allow_process`
- `key='FS  '` (0x46532020) : `allow_fs`
- `key='FSRT'` (0x46535254) : `fs_root` (string)
- `key='TLSI'` (0x544C5349) : `allow_insecure_tls`
- `key='LOOP'` (0x4C4F4F50) : `restrict_loopback_only`
- `key='STEP'` (0x53544550) : `max_steps` (int)
- `key='STAK'` (0x5354414B) : `max_stack` (int)

## Procédures

Les procédures sont enregistrées dynamiquement par ID, puis appelées depuis le bytecode.

### Convention d’appel

- Avant `CALLP <id> <argc>` : la pile contient `[..., arg0, arg1, ... argN-1]`
- Après `CALLP` : la pile contient `[..., status:int, result:value]`
  - `status = 0` : OK
  - `status != 0` : erreur (`BCERR_*`), `result` vaut `nil`

Une erreur survenant **dans une procédure** (ex: `DIV` par 0, type error, etc.) ne crash pas toute la VM :
l’exécution unwind jusqu’à l’appelant et `CALLP` retourne `status != 0`.

### Instructions

- `PROCSET <id> <argc> <label>`
  - Enregistre/overwrite la procédure `id` avec `argc` paramètres et l’adresse `label` (offset absolu du code).
- `PROCDEL <id>`
  - Supprime la procédure (si absente : no-op).
- `CALLP <id> <argc>`
  - Appelle la procédure ; retourne toujours `(status, result)`.
- `ARG <idx>`
  - Dans une procédure uniquement : pousse une **copie** de l’argument `idx` (0-based).
- `RET`
  - Retourne à l’appelant.
  - Retourne la valeur au sommet de pile **si** elle est au-delà des arguments, sinon `nil`.
- `RAISE`
  - Pop un `int code` et déclenche une erreur (unwind si dans une procédure).
- `SWAP`
  - Échange les 2 valeurs au sommet de pile.

### Exemple minimal

```asm
PROCSET 1 2 add

PUSHI 40
PUSHI 2
CALLP 1 2
HOST PRINT 1    ; result
HOST PRINT 1    ; status
HALT

add:
    ARG 0
    ARG 1
    ADD
    RET
```
