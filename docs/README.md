# BCVM — Bytecode Runtime (C, cross‑platform)

> **Purpose:** Secure, minimal, extensible **bytecode runtime** (no compiler) with ints/floats/strings, control‑flow, and **host calls** for printing, timing, **process exec (opt‑in)** and **networking (opt‑in)**. Designed **CLI‑first**, portable **Linux/Windows**.

> **Safety:** By default, **network** and **process execution are disabled**. Enable explicitly via CLI flags or env vars. Network is **loopback‑only** by default.

## Build

### CMake
```bash
mkdir build && cd build
cmake .. -DBCVM_ENABLE_NETWORK=ON -DBCVM_ENABLE_PROCESS=OFF
cmake --build . --config Release
```

### Make (Linux convenience)
```bash
make
```

On Windows (MSVC): use CMake; link with `ws2_32` is handled.

## Run

```bash
# Allow network (loopback only) and set step limit
BCVM_ALLOW_NETWORK=1 BCVM_MAX_STEPS=200000 ./bcvm program.bc

# Allow process execution (dangerous; off by default)
BCVM_ALLOW_PROCESS=1 ./bcvm program.bc
```

Or with flags:
```bash
./bcvm -n -s 200000 program.bc
```

## Bytecode format

Little‑endian binary:

```
u32 magic   = 'BCVM'
u8  version = 1
u8  flags
u16 n_ints, u16 n_floats, u16 n_strings, u16 n_globals
u32 code_size
[int64  x n_ints]
[double x n_floats]
[u32 len + bytes x n_strings]
[u8 code ...] (length = code_size)
```

### Stack VM — Instructions

| Opcode         | Bytes | Stack in → out           | Description |
|----------------|-------|--------------------------|-------------|
| `NOP`          | 1     | —                        | No‑op |
| `HALT`         | 1     | —                        | Stop program |
| `PUSHI idx`    | 3     | — → int                  | Push int constant |
| `PUSHF idx`    | 3     | — → float                | Push float constant |
| `PUSHS idx`    | 3     | — → string               | Push string constant |
| `POP`          | 1     | a → —                    | Discard top |
| `DUP`          | 1     | a → a a                  | Duplicate top |
| `LOADG idx`    | 3     | — → v                    | Load global |
| `STOREG idx`   | 3     | v → —                    | Store global |
| `ADD/SUB/MUL/DIV` | 1  | a b → r                  | Numeric ops (int/float with promotion) |
| `EQ/NEQ/LT/LE/GT/GE` | 1 | a b → bool            | Numeric compare or string compare (EQ/NEQ) |
| `CONCAT`       | 1     | s1 s2 → s                | String concat |
| `TOINT/TOFLT/TOSTR` | 1 | a → converted           | Type conversions |
| `JMP rel32`    | 5     | —                        | Relative jump |
| `JT rel32`     | 5     | cond → —                 | Jump if true |
| `JF rel32`     | 5     | cond → —                 | Jump if false |
| `HOST id u8argc` | 4   | args… → ret?             | Host call (see below) |

### Host calls (IDs)

> **Disabled by default** unless policy allows.

- `PRINT` (0): print args (any) + newline. Returns nothing.
- `STRLEN` (1): `(string) → (int)`.
- `SLEEP_MS` (2): `(int ms) → ()`.
- `TIME_MS` (3): `() → (int ms)`.

Process (opt‑in `BCVM_ALLOW_PROCESS=1`):  
- `PROC_EXEC` (10): `("prog", "arg1", "arg2", ...) → (exit_code:int)`.

Network (opt‑in `BCVM_ALLOW_NETWORK=1`, loopback only by default):  
- `NET_CONNECT` (20): `("host","port") → (sock:int)`  
- `NET_SEND` (21): `(sock:int, data:string) → (sent:int)`  
- `NET_RECV` (22): `(sock:int, max:int) → (data:string)`  
- `NET_CLOSE` (23): `(sock:int) → ()`  
- `NET_LISTEN` (24): `("host","port") or ("port") → (listener:int)`  
- `NET_ACCEPT` (25): `(listener:int) → (sock:int)`

## Security & Policy

- **No JIT**, no dynamic code generation.  
- **Strict bounds checks** on stack, constants, code.  
- **Memory‑safe patterns**: ref‑counted strings, zero leaks on teardown.  
- **Policy defaults**: network/process **off**; loopback‑only when network on.  
- **Step limit** to avoid infinite loops (`BCVM_MAX_STEPS`).  
- **No implicit file I/O** provided (can be added with care).

## Tests

Build tests:
```bash
cmake -S . -B build && cmake --build build
./build/bcvm_tests
# Prints "Hello world" then "OK"
```

## Example program (Hello World)

The test generator creates a bytecode that does:
```
PUSHS "Hello"
PUSHS " world"
CONCAT
HOST PRINT, argc=1
HALT
```

## Extending

- Add opcodes in `include/bytecode.h`, implement in `src/vm.c`.
- Add host calls in `include/host.h`, implement in `src/host.c`.
- Keep **policy checks** for anything sensitive.
- Prefer small, verifiable changes; keep the VM API stable (`vm_execute`).

## Disclaimer

This runtime is for **educational and defensive simulation**. Dangerous capabilities (process/network) are **opt‑in** and **policy‑restricted**. Use responsibly and lawfully.


## New string & file ops

Host calls (IDs):
- `STR_FIND` (30): `("haystack","needle") → (index:int or -1)`
- `STR_REPLACE` (31): `("haystack","needle","repl") → (string)`
- `RE_MATCH` (32): `("pattern","text") → (1/0)` *(POSIX only; Windows/MSVC: not available)*
- `RE_REPLACE` (33): `("pattern","text","repl") → (string)` *(POSIX only)*

File I/O (policy-gated):
- `FILE_READ` (40): `("path") → (string)` (≤1 MB)
- `FILE_WRITE` (41): `("path","data") → (bytes:int)`

### Enable file I/O safely
```bash
export BCVM_ALLOW_FS=1
export BCVM_FS_ROOT="$(pwd)/sandbox"  # restrict to this directory
mkdir -p sandbox
python3 tools/bcasm.py examples/file_io.bcasm -o build/file_io.bc
./build/bcvm build/file_io.bc
```

### String ops examples
```bash
python3 tools/bcasm.py examples/str_ops.bcasm -o build/str_ops.bc
./build/bcvm build/str_ops.bc
```

### Regex examples (POSIX)
```bash
python3 tools/bcasm.py examples/regex_replace.bcasm -o build/regex.bc
./build/bcvm build/regex.bc
```


## Architecture

```
bcvm/
├─ include/           # API publique (VM, bytecode, host, policy, platform)
├─ src/
│  ├─ vm.c            # Boucle fetch-decode-execute (stack VM)
│  ├─ bytecode.c      # Chargement format .bc (const pools + code)
│  ├─ value.c         # Types sûrs (int, float, bool, string refcountée)
│  ├─ host.c          # Fonctions "hôte" (print, time, réseau, fs, etc.)
│  ├─ policy.c        # Politiques d'exécution (réseau/fs/process, quotas)
│  ├─ platform_posix.c# Abstractions POSIX (spawn, sockets, temps, paths)
│  ├─ platform_win.c  # Abstractions Windows (CreateProcess, WinSock, paths)
│  ├─ util.c          # Helpers de lecture binaire
│  └─ main.c          # binaire bcvm (parse flags/env, exécute .bc)
├─ tools/bcasm.py     # Assembleur minimal → .bc
├─ examples/          # Programmes exemple .bcasm
└─ tests/             # Tests de smoke (Hello world)
```

### Cycle d'exécution
1. **Assembler** convertit `.bcasm` → **.bc** (header + pools + code).
2. `bcvm` charge le **bytecode**, initialise **VM + Host + Policy**.
3. La VM exécute **opcode par opcode** sur une **pile**.
4. Les appels sensibles passent par **host.c** avec **vérification Policy**.
5. En fin d'exécution, toutes les ressources sont libérées (**no leak**).

## Jeu d'opcodes (stack-based)

Catégories et effets (top de pile à droite) :

### Constantes & pile
- `NOP` — aucune action
- `HALT` — stop
- `PUSHI idx` — `→ int`
- `PUSHF idx` — `→ float`
- `PUSHS idx` — `→ string`
- `POP` — `a → ·`
- `DUP` — `a → a a`

### Globaux
- `LOADG idx` — `· → v`
- `STOREG idx` — `v → ·`

### Arithmétique (promotion float auto)
- `ADD|SUB|MUL|DIV` — `a b → r` (check division 0)

### Comparaisons
- `EQ|NEQ|LT|LE|GT|GE` — `a b → bool` (numérique ou string pour EQ/NEQ/LT/LE/GT/GE sur strings via `strcmp`)

### Chaînes & conversions
- `CONCAT` — `s1 s2 → s`
- `TOINT|TOFLT|TOSTR` — `a → converted`

### Contrôle
- `JMP rel32` — saut relatif
- `JT rel32` — `cond → ·` si vrai
- `JF rel32` — `cond → ·` si faux

### Appels hôte
- `HOST id argc` — `args… → ret?` (IDs ci-dessous)

## Host calls

### Utilitaires (sans risque)
- `PRINT(0)` : affiche args
- `STRLEN(1)` : `(string) → (int)`
- `SLEEP_MS(2)` : `(int)`
- `TIME_MS(3)` : `() → (int ms)`

### Process (opt-in)
- `PROC_EXEC(10)` : `("prog","arg1",...) → exit_code`
  - **désactivé** par défaut (`BCVM_ALLOW_PROCESS=1` pour activer)

### Réseau (opt-in, loopback par défaut)
- `NET_CONNECT(20)` : `("host","port") → sock`
- `NET_SEND(21)` : `(sock,int|string) → sent`
- `NET_RECV(22)` : `(sock,max) → string`
- `NET_CLOSE(23)` : `(sock)`
- `NET_LISTEN(24)` : `("host","port")|("port") → listener`
- `NET_ACCEPT(25)` : `(listener) → sock`
  - **Politique** : `BCVM_ALLOW_NETWORK=1`, `BCVM_LOOPBACK_ONLY=1` par défaut

### Chaînes avancées
- `STR_FIND(30)` : `("hay","needle") → index|-1`
- `STR_REPLACE(31)` : `("hay","needle","repl") → string`

### Regex (POSIX uniquement)
- `RE_MATCH(32)` : `("pattern","text") → 1|0`
- `RE_REPLACE(33)` : `("pattern","text","repl") → string`

> **Pourquoi pas de regex sous Windows (MSVC) ?**  
> Le projet utilise l’API **POSIX `regex.h`** indisponible nativement sous MSVC.  
> Alternatives possibles : **PCRE2**/Oniguruma ou une **mini-implémentation embarquée**.  
> Pour garder le runtime **léger et sans dépendances**, les regex sont **désactivées** sur Windows par défaut (un message explicite est affiché).

### Fichiers (opt-in + sandbox)
- `FILE_READ(40)` : `("path") → string` (≤ 1 MiB)
- `FILE_WRITE(41)` : `("path","data") → bytes`
  - **Politique** : `BCVM_ALLOW_FS=1` et (optionnel) `BCVM_FS_ROOT=/chemin/sandbox`
  - Les chemins sont **normalisés** (`platform_realpath`) et **vérifiés** contre `FS_ROOT`.

## Politiques (env)
- `BCVM_ALLOW_NETWORK=1` — autorise réseau (loopback-only par défaut)
- `BCVM_LOOPBACK_ONLY=0` — lève la restriction loopback
- `BCVM_ALLOW_PROCESS=1` — autorise `PROC_EXEC`
- `BCVM_ALLOW_FS=1` — autorise I/O fichiers
- `BCVM_FS_ROOT=/safe/dir` — sandbox fichiers
- `BCVM_MAX_STEPS=200000` — limite d’instructions
- `BCVM_MAX_STACK=1024` — taille pile

## Sécurité mémoire
- Vérifications de bornes pile/const/code
- Strings **référencées** (refcount) et libérées correctement
- Pas de JIT, pas de code self-modifying
- Step-limit pour éviter les boucles infinies
- Politique stricte par défaut (réseau/process/fs **off**)
