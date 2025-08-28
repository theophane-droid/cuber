# FFI (libffi)

Appels dynamiques vers des bibliothèques natives : ouverture de libs, résolution de symboles, construction de signature, marshalling, structures et mémoire.

## Kinds (types primitifs)

| Kind | Code | C natif | Notes |
|---|---:|---|---|
| `FFI_KIND_I8`  | 1  | `int8_t`   |  |
| `FFI_KIND_U8`  | 2  | `uint8_t`  |  |
| `FFI_KIND_PTR` | 3  | `void*`    | Handles/pointeurs |
| `FFI_KIND_CSTR`| 4  | `char*`    | UTF‑8, marshalling auto |
| `FFI_KIND_I32` | 5  | `int32_t`  |  |
| `FFI_KIND_U32` | 6  | `uint32_t` |  |
| `FFI_KIND_I64` | 7  | `int64_t`  | x64 : time_t/size_t‑like selon API |
| `FFI_KIND_U64` | 8  | `uint64_t` | x64 : size_t |
| `FFI_KIND_F32` | 9  | `float`    |  |
| `FFI_KIND_F64` | 10 | `double`   |  |
| `FFI_KIND_WSTR`| 11 | `wchar_t*` | UTF‑8 ↔ UTF‑16LE |

## Host calls FFI (résumé)

- `FFI_LIB_OPEN(path)` → handle>0
- `FFI_LIB_SYM(handle, name)` → funcptr (int) ou 0
- `FFI_LIB_CLOSE(handle)`
- Signature : `FFI_SIG_BEGIN(abi)`, `FFI_SIG_PARAM(kind)`, `FFI_SIG_RET(kind)`, `FFI_SIG_CLEAR()`
- Types : `FFI_TDEF_PRIMITIVE(kind)` → `type_id`
- Structs : `FFI_TDEF_STRUCT_*`, `FFI_STRUCT_NEW`, `FFI_STRUCT_GET/SET`
- Mémoire : `FFI_MEM_READ/WRITE`, `PTR_ALLOC/FREE`, `PTR_PEEK*/POKE*`
- Appel : `FFI_CALL(funcptr, nargs, ...)`

## ABI

- x64 Linux/macOS : `FFI_DEFAULT_ABI`
- x64 Windows : `FFI_WIN64` (sélectionné via alias local)

## Marshalling

- VM→C : copies alignées, `PTR` = cast `int64→void*`, `CSTR/WSTR` convertis/copiés.
- C→VM : scalaires → `INT/FLOAT`, `PTR` → `INT`, `CSTR/WSTR` → `STRING` UTF‑8 (copie).
- Structs : passées **par pointeur**. _Retour struct par valeur : non géré._

## Offsets

Les offsets de champs sont **en octets**, dépendants de l’ABI. Vérifiez sur la cible.

## Exemples

### getpid / getppid (Linux)

```asm
PUSHS "libc.so.6"
HOST FFI_LIB_OPEN 1
STOREG 1

; getpid
LOADG 1
PUSHS "getpid"
HOST FFI_LIB_SYM 2
STOREG 2

PUSHI #0
HOST FFI_SIG_BEGIN 1
PUSHI #5              ; I32
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_RET 1

LOADG 2
PUSHI #0
HOST FFI_CALL 2
HOST PRINT 1
```

### time(NULL) (x64)

```asm
PUSHS "libc.so.6"
HOST FFI_LIB_OPEN 1
STOREG 1

LOADG 1
PUSHS "time"
HOST FFI_LIB_SYM 2
STOREG 2

PUSHI #0
HOST FFI_SIG_BEGIN 1
PUSHI #7              ; I64 retour
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_RET 1
PUSHI #3              ; PTR (time_t*)
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1

LOADG 2
PUSHI #1
PUSHI #0              ; NULL
HOST FFI_CALL 3
HOST PRINT 1
```

### gethostname (buffer OUT)

```asm
PUSHS "libc.so.6"
HOST FFI_LIB_OPEN 1
STOREG 1

LOADG 1
PUSHS "gethostname"
HOST FFI_LIB_SYM 2
STOREG 2

PUSHI #0
HOST FFI_SIG_BEGIN 1
PUSHI #5              ; int
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_RET 1
PUSHI #3              ; char*
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1
PUSHI #8              ; size_t (U64 x64)
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1

PUSHI #256
HOST PTR_ALLOC 1
STOREG 3

LOADG 2
PUSHI #2
LOADG 3
PUSHI #256
HOST FFI_CALL 4
HOST PRINT 1

LOADG 3
PUSHI #256
HOST FFI_MEM_READ 2
HOST PRINT 1

LOADG 3
HOST PTR_FREE 1
```

### Windows : MessageBoxW

```asm
PUSHS "user32.dll"
HOST FFI_LIB_OPEN 1
STOREG 1

LOADG 1
PUSHS "MessageBoxW"
HOST FFI_LIB_SYM 2
STOREG 2

PUSHI #0
HOST FFI_SIG_BEGIN 1
PUSHI #5
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_RET 1

PUSHI #3  ; HWND
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1
PUSHI #11 ; LPCWSTR
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1
PUSHI #11 ; LPCWSTR
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1
PUSHI #6  ; UINT
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1

LOADG 2
PUSHI #4
PUSHI #0
PUSHS "Hello from mbc"
PUSHS "mbc"
PUSHI #0
HOST FFI_CALL 6
```
