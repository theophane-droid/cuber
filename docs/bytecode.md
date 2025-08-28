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
