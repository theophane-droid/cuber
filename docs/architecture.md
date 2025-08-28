# Architecture et modèle d’exécution

## Composants

- **VM / Interpréteur** (`vm_core.c`, `vm_exec.c`) : pile, globals, constantes, boucle d’opcodes.
- **Chargeur bytecode** (`bytecode.c`) : lit l’en‑tête, charge pools et section code.
- **Valeurs** (`value.c`, `bcvm.h`) : `Value` (NIL/BOOL/INT/FLOAT/STRING) et `BcString` (référence‑comptée).
- **Host layer** (`host.c`) : primitives OS (print, réseau, fichiers, processus, regex).
- **FFI** (`host_ffi.c`, `ffi_types.c`) : libffi, signatures, structs, mémoire.
- **Plate‑forme** (`platform_posix.c` / `platform_win.c`) : implémentations dépendantes de l’OS.
- **Policy** (`policy.c`) : autorisations et limites d’exécution.
- **Utilitaires** (`util.c`) : helpers génériques.
- **Entrée** (`main.c`) : CLI, construction VM/Host/Policy, `vm_execute`.

## Schéma (haut niveau)

```mermaid
flowchart LR
  BC[bytecode .bc] -->|bc_load_file| VM[VM]
  subgraph Runtime
    VM -->|opcodes| Exec[vm_exec]
    VM -->|host_call(id,argc)| Host[host.c]
    Host -->|réseau,fichiers,proc,regex…| OS1[(OS)]
    Host --> FFI[host_ffi.c]
    FFI --> libffi[libffi]
    FFI --> SysLib[syslib]
  end
  Policy[Policy (env/CLI)] --> VM
  Exec --> VM
```

## Structures clés

```c
typedef enum { VAL_NIL, VAL_BOOL, VAL_INT, VAL_FLOAT, VAL_STRING } ValueType;

typedef struct BcString {
    size_t len, cap;
    int    refcount;
    char  *data;
} BcString;

typedef struct Value {
    ValueType type;
    union { int64_t i; double f; bool b; BcString* s; } as;
} Value;

struct VM {
    const Bytecode* bc;
    Host* host;
    Policy* policy;
    Value stack[BCVM_MAX_STACK];
    int    sp;                // stack pointer
    Value  globals[BCVM_MAX_GLOBALS];
    const uint8_t* ip;        // instruction pointer
    const uint8_t* code_end;  // fin du buffer code
};
```

- **Pile** bornée (`BCVM_MAX_STACK` ~ 1024).
- **Globals** pour handles/valeurs persistantes (ex. handle de lib).
- **`ip`** avance octet par octet (opcode + opérandes).

## Boucle d’exécution (résumé)

1. **Fetch** de l’opcode à `ip`.
2. **Decode** des opérandes, vérif des bornes.
3. **Execute** : pile/globals/const‑pools, host call si `HOST`.
4. **Erreurs** gérées via `BcErr` (voir `security_policy.md`).

## Gestion de la pile

- `PUSH*` poussent des `Value`.
- Binaires : pop `rhs`, puis `lhs` → push résultat.
- `STOREG i` pop → `globals[i]`. `LOADG i` push `globals[i]`.
- Host calls : pop `argc` args, push éventuel retour.
