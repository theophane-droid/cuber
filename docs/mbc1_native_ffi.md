# Native-FFI haut niveau (POC)

But : appeler simplement des API Windows/Linux en mbc1 à partir de signatures C (docs Microsoft / man pages),
**sans modifier la VM**.

Implémentation : `tools/mbc1.py` exécute un **préprocesseur** (source->source) avant `ast.parse`.

Le coeur est dans `tools/mbc1lib/nativeffi.py` (design extensible par "règles"),
et les directives sont remplacées par des fonctions mbc1 ordinaires qui n'utilisent que :
- `ffi.import_ / ffi.call / ffi.last_err`
- `mem.*` (alloc, ptr, read/write, get_le/set_le)
- `enc.*` (CSTRZ/UTF16LEZ)

## Directives

### `lib("...")`
Sélectionne la bibliothèque utilisée par `extern(...)` suivants.
Exemples :
- `lib("kernel32.dll")`
- `lib("libc.so.6")`

### `abi("auto"|"win64"|"posix64")`
Choisit les conventions/types implicites.
- `auto` : heuristique simple (".dll" => win64, sinon posix64)

### `typedef("NAME", "ALIAS")`
Ajoute/override un typedef interne (compile-time).
Exemple : `typedef("LPDWORD", "DWORD*")`

### `extern("<signature>", ["auto"|"raw"], [bufsize])`
Génère une fonction mbc1 wrapper à partir d'une signature.
- `mode="raw"` : wrapper minimal, vous passez **tous** les arguments dans l'ordre exact et la fonction appelle
  directement `ffi.call(...)`.
- `mode="auto"` : le compilateur tente de créer un wrapper ergonomique (POC : quelques patterns).

`bufsize` : taille par défaut utilisée par certains wrappers auto (ex : buffers).

## Mode auto : ce qui est pris en charge

### 1) OUT string Windows (pattern ... LPWSTR + LPDWORD en fin de signature)
Exemple :
```python
lib("kernel32.dll")
extern("BOOL WINAPI GetComputerNameW(LPWSTR lpBuffer, LPDWORD nSize)")

def main():
    config.set("POLY", "FFI ", 1)
    name = GetComputerNameW()   # wrapper auto : 0 param côté utilisateur
    print("name=", name)
```
Le wrapper auto :
- alloue un buffer UTF-16 (`mem.new(chars*2)`)
- alloue un DWORD `nSize` en mémoire
- appelle l'API avec `mem.ptr(...)`
- reconvertit le buffer en string (`enc.utf16lez_to_str`)

### 2) POSIX getcwd (pattern char* buf, size_t size)
```python
lib("libc.so.6")
extern("char* getcwd(char* buf, size_t size)")
```
Le wrapper auto alloue `bufsize` octets et renvoie la string.

## Structs, pointers et HANDLE : modèle conseillé

La VM manipule surtout : `int`, `float`, `str`, `bytes` et des handles mémoire (retours `mem.new`, `mem.pin`, `struct.new`).

- **Struct en entrée** : déclarez la struct en mbc1 via `struct("""...""")`, créez un handle `S.new()`, puis passez
  `mem.ptr(handle)` à l'appel FFI (ou utilisez `mode="raw"`).
- **Struct en sortie** : allouez la struct (`S.new()`), passez `mem.ptr(...)`, puis lisez les champs (`S.field(handle)`).
- **HANDLE** : passez l'entier tel quel (un HANDLE est un pointeur opaque). Les wrappers auto ne "touchent" pas les HANDLE.

## Règles auto (extensible)

Le préprocesseur applique des règles dans cet ordre (première qui match) :
- Windows : OUT WSTR + size → retourne `str`
- POSIX : getcwd → retourne `str`
- Windows : size-query-then-alloc (ex: GetTokenInformation) → retourne `bytes`
- Windows : ReadProcessMemory → retourne `bytes`
- fallback : wrapper `raw` (pas de magie, seulement conversion IN strings)

## Ajouter une règle

Éditer `tools/mbc1lib/nativeffi.py` :
- ajouter une fonction `_gen_*` qui reçoit `(lib, fs, typedefs, ...)` et renvoie `str|None`
- l'enregistrer dans `gen_wrapper(...): if mode=="auto": ...` avant le fallback.

Contrainte : tout doit se faire via `ffi.*`, `mem.*`, `enc.*`, `bytes.*`, `sys.*` (pas de nouveau hostcall).

## Extensibilité (notes)

La POC est volontairement minimale. La suite logique consiste à :
1) construire une table de règles de marshalling par type (win/posix) :
   - IN string : `str` -> `mem.pin(enc.*)` -> `mem.ptr`
   - OUT string : allocation auto + decode
   - pointer vers struct : accepter un handle `mem/struct` et passer `mem.ptr`
2) ajouter un format d'annotation optionnel pour lever l'ambiguïté (sans VM change), par ex :
   - `extern("BOOL Foo(_In_ HANDLE h, _Out_ DWORD* out)")`
   - ou un mini DSL : `extern("Foo", in=["HANDLE"], out=["DWORD"], ...)`

L'objectif est que la couche évolue dans `tools/mbc1.py` (compile-time), sans toucher au bytecode ni au runtime.
