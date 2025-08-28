# Vue d’ensemble

La FFI te permet d’**appeler dynamiquement** des fonctions natives (exportées par des bibliothèques système ou tierces) directement depuis le bytecode mbc, **sans recompiler ton binaire** :

1. **Charger** une bibliothèque (`FFI_LIB_OPEN`)
2. **Résoudre** le symbole d’une fonction (`FFI_LIB_SYM`)
3. **Définir la signature** (ABI, types retour + paramètres)

   * `FFI_SIG_BEGIN`, `FFI_TDEF_PRIMITIVE` / builder struct, `FFI_SIG_PARAM`, `FFI_SIG_RET`
4. **Appeler** la fonction avec `FFI_CALL` (les arguments VM sont convertis en C)

Le runtime effectue le **marshaling** (conversion VM → C) et le **demarshaling** (retour C → VM).
En cas d’erreur dans un hostcall, la VM place **BCERR\_HOSTCALL (=8)** comme dernier code.

---

# Les types FFI (kinds) et l’ABI

## Kinds supportés (côté mbc)

> Les valeurs exactes viennent de `ffi_types.h`. La table ci-dessous reflète la convention habituelle présente dans ton projet :

| Kind            | Code (usuel) | C natif                       | Utilisation typique                       |
| --------------- | ------------ | ----------------------------- | ----------------------------------------- |
| `FFI_KIND_I8`   | 1            | `int8_t`                      | entiers signés 8 bits                     |
| `FFI_KIND_U8`   | 2            | `uint8_t`                     | entiers non signés 8 bits                 |
| `FFI_KIND_PTR`  | 3            | `void*`                       | pointeurs génériques (HANDLE, HWND, etc.) |
| `FFI_KIND_CSTR` | 4            | `char*`                       | chaînes C UTF-8 (terminées par `\0`)      |
| `FFI_KIND_I32`  | 5            | `int32_t`                     | entiers signés 32 bits                    |
| `FFI_KIND_U32`  | 6            | `uint32_t`                    | entiers non signés 32 bits                |
| `FFI_KIND_I64`  | 7            | `int64_t`                     | entiers signés 64 bits / `time_t` (x64)   |
| `FFI_KIND_U64`  | 8            | `uint64_t`                    | entiers non signés 64 bits                |
| `FFI_KIND_F32`  | 9            | `float`                       | flottant simple précision                 |
| `FFI_KIND_F64`  | 10           | `double`                      | flottant double précision                 |
| `FFI_KIND_WSTR` | 11           | `wchar_t*` (UTF-16LE attendu) | API Windows wide (W)                      |

**Notes importantes :**

* `PTR` est le “joker” pour tout **type pointeur** (ex : `void*`, `HANDLE`, `HWND`, `FILE*`, etc.).
* `CSTR` suppose de l’UTF-8 côté VM ; `WSTR` convertit (UTF-8 ↔ UTF-16LE) pour s’aligner sur les API Windows “W”.
* `size_t` sur x86\_64 vaut 64 bits → préfère `U64`/`I64` pour les retours de type longueur (ex: `strlen`).
* Pour des structures **opaques** (ex: `FILE`, `DIR`, `OVERLAPPED`), passe **un `PTR`**.

## ABI

* `FFI_SIG_BEGIN` prend un identifiant ABI : sur Linux/macOS x64, **ABI par défaut** suffit.
* Sur Windows x64, il n’existe **qu’un ABI** (pas de stdcall/x64 custom) ; le mapping interne traite `FFI_ABI_WIN64` → `FFI_WIN64` si demandé.
* Sur systèmes 32 bits (si tu y vas un jour) : attention aux ABI (`cdecl`, `stdcall`, etc.). Dans ce projet, l’implémentation est orientée x64.

---

# Cycle signature → appel

1. `FFI_SIG_BEGIN abi`
2. Pour **chaque paramètre** :
   a) `FFI_TDEF_PRIMITIVE <kind>` (ou définir/obtenir un type struct)
   b) `FFI_SIG_PARAM`
3. **Retour** :
   a) `FFI_TDEF_PRIMITIVE <kind>` (ou type struct)
   b) `FFI_SIG_RET`
4. `FFI_CALL` avec `(funcptr, nargs, args...)`

   * `nargs` doit **égaler** le nombre de paramètres enregistrés dans la signature.
   * Le **retour** est automatiquement converti et **poussé sur la pile** VM.

> Tu peux réinitialiser la signature avec `FFI_SIG_CLEAR` ou relancer un `FFI_SIG_BEGIN`.

---

# Référence **instructions / hostcalls**

Pour chaque case, voici : **but**, **stack / args**, **retour**, **erreurs fréquentes**, **notes**.

## Bibliothèques & symboles

### `HOST_FFI_LIB_OPEN`

* **But :** ouvrir une bibliothèque partagée.
* **Args :** 1 (`VAL_STRING`) → nom/chemin, p.ex. `"libc.so.6"`, `"libSystem.B.dylib"`, `"kernel32.dll"`.
* **Retour :** `VAL_INT` handle (>0) si succès, 0 si échec.
* **Erreurs :** mauvais type d’arg, lib introuvable.
* **Notes :** le handle est un **indice dans un tableau** interne (1..31).

### `HOST_FFI_LIB_SYM`

* **But :** résoudre l’adresse d’un symbole (fonction).
* **Args :** 2 (`handle:int`, `name:string`)
* **Retour :** `VAL_INT` pointeur fonction (adresse) ou 0 si échec.
* **Erreurs :** handle invalide, symbole non exporté.

### `HOST_FFI_LIB_CLOSE`

* **But :** fermer une bibliothèque précédemment ouverte.
* **Args :** 1 (`handle:int`)
* **Retour :** `VAL_INT` code de retour système (0=OK, -1/errno si dispo).
* **Erreurs :** handle invalide.

## Construction de signature

### `HOST_FFI_SIG_BEGIN`

* **But :** (re)commencer une signature, spécifier l’ABI.
* **Args :** 1 (`abi:int`) → 0 = défaut.
* **Retour :** rien (0)
* **Erreurs :** mauvais type.
* **Notes :** remet à zéro la liste de paramètres & le retour.

### `HOST_FFI_SIG_PARAM`

* **But :** ajouter **un paramètre** (type déjà empilé).
* **Args :** 1 (`type_id:int`) → fourni par `FFI_TDEF_PRIMITIVE` ou struct builder.
* **Retour :** rien (0)
* **Erreurs :** dépassement du nombre max de params, mauvais type.

### `HOST_FFI_SIG_RET`

* **But :** définir le **type de retour** (type déjà empilé).
* **Args :** 1 (`type_id:int`)
* **Retour :** rien (0)

### `HOST_FFI_SIG_CLEAR`

* **But :** vider la signature (params + retour).
* **Args :** 0
* **Retour :** rien (0)

## Création de types

### `HOST_FFI_TDEF_PRIMITIVE`

* **But :** obtenir un **type\_id** pour un **kind** primitif.
* **Args :** 1 (`kind:int`) → voir tableau des kinds.
* **Retour :** `VAL_INT` = type\_id (>0).
* **Erreurs :** kind inconnu.

### `HOST_FFI_TDEF_STRUCT_BEGIN`

* **But :** init d’un **builder** de type struct.
* **Args :** 0
* **Retour :** 0
* **Notes :** mono-instance globale (simple).

### `HOST_FFI_TDEF_STRUCT_FIELD`

* **But :** ajouter un **champ** au builder struct.
* **Args :** 2 (`type_id:int`, `pad_bytes:int`)
* **Retour :** 0
* **Important :** `pad_bytes` ajoute des **octets de bourrage** *avant* ce champ.
* **Notes :** on s’appuie sur un layout “C-like” approximatif ; pour la lecture/écriture, tu utiliseras des **offsets explicites** (voir `STRUCT_GET/SET`).

### `HOST_FFI_TDEF_STRUCT_END`

* **But :** finalise le builder struct → obtient un **type\_id** de struct.
* **Args :** 0
* **Retour :** `VAL_INT` type\_id (>0) si ok.
* **Notes :** le type struct aura `is_struct=1`, une taille/align approximés.

## Allocation & accès mémoire structures

> **Important :** Les lectures/écritures de champs s’effectuent via **type du champ** + **offset** en octets, **pas** via le type struct (tu gères donc tes offsets selon la plate-forme/ABI).

### `HOST_FFI_STRUCT_NEW`

* **But :** allouer un bloc pour une instance de **struct**.
* **Args :** 1 (`type_id:int`) → **struct** !
* **Retour :** `VAL_INT` pointeur (adresse).
* **Notes :** mémoire zéro-initialisée, à libérer via `PTR_FREE` si nécessaire.

### `HOST_FFI_STRUCT_GET`

* **But :** lire une **valeur** d’un champ élémentaire à un **offset**.
* **Args :** 3 (`ptr:int`, `field_type_id:int`, `offset:int`)
* **Retour :** la valeur convertie en `Value` VM (int/float/string/ptr).
* **Erreurs :** si `field_type_id` est un struct (non supporté), offset invalide.

### `HOST_FFI_STRUCT_SET`

* **But :** écrire une **valeur** dans un champ élémentaire à un **offset**.
* **Args :** 4 (`ptr:int`, `field_type_id:int`, `offset:int`, `val`)
* **Retour :** `0` si ok.
* **Notes :** pour `CSTR`/`WSTR`, on stocke un **pointeur** (non-possesseur).

## Mémoire brute

### `HOST_FFI_MEM_READ`

* **But :** lire **N octets** depuis un pointeur.
* **Args :** 2 (`ptr:int`, `len:int`)
* **Retour :** `VAL_STRING` contenant la copie.
* **Notes :** pratique pour récupérer le contenu d’un buffer (ex : `gethostname`).

### `HOST_FFI_MEM_WRITE`

* **But :** écrire un **buffer** à une adresse.
* **Args :** 2 (`ptr:int`, `data:string`)
* **Retour :** `VAL_INT` nb d’octets écrits.

## Pointeurs bruts (helpers)

### `HOST_PTR_ALLOC`

* **But :** allouer N octets.
* **Args :** 1 (`len:int`)
* **Retour :** `VAL_INT` pointeur.

### `HOST_PTR_FREE`

* **But :** libérer un pointeur alloué (ou retourné par API).
* **Args :** 1 (`ptr:int`)
* **Retour :** `VAL_INT` (0=ok).

### `HOST_PTR_PEEK8/16/32/64` (lecture)

* **Args :** 1 (`ptr:int`)
* **Retour :** `VAL_INT` (valeur lue).

### `HOST_PTR_POKE8/16/32/64` (écriture)

* **Args :** 2 (`ptr:int`, `val:int`)
* **Retour :** `VAL_INT` (0=ok).

## Appel

### `HOST_FFI_CALL`

* **But :** exécuter l’appel via libffi.
* **Args :** `2 + nargs` → (`funcptr:int`, `nargs:int`, `arg1`, `arg2`, …)
* **Retour :** la **valeur de retour** (ou `nil` si void).
* **Erreurs :** `nargs` ≠ nb params définis, type/ABI incompatible, marshalling impossible.

---

# Marshaling / Demarshaling (comment ça convertit)

* **VM → C (entrée)**

  * `I8/U8/I16/U16/I32/U32/I64/U64` : cast natif & copie dans un slot aligné.
  * `F32/F64` : copie.
  * `PTR` : l’entier VM est converti en `void*`.
  * `CSTR` : **si tu déclares le paramètre en `CSTR`**, le runtime **duplique** la chaîne UTF-8 VM vers un `char*` temporaire valide pour l’appel.
  * `WSTR` : conversion **UTF-8 → UTF-16LE** puis passage comme `wchar_t*` Windows-like.
  * **Struct** : passée **par pointeur** (l’arg VM doit être l’adresse).

* **C → VM (retour)**

  * scalaires/pointeurs : convertis en `VAL_INT`/`VAL_FLOAT`.
  * `CSTR` : converti en `VAL_STRING` UTF-8 (copie).
  * `WSTR` : converti en UTF-8 (copie).
  * **Struct** : si retour par pointeur → **adresse** poussée (int).
    (Retour par valeur de struct n’est pas pris en charge dans cette version simplifiée.)

> **Arène temporaire & `FFI_MAKE_CSTR/WSTR` :**
> `FFI_MAKE_CSTR`/`FFI_MAKE_WSTR` allouent un **buffer temporaire** interne. Comme l’arène est réinitialisée à chaque hostcall et au début de `FFI_CALL`, **évite** de t’en servir pour produire un *PTR* à réutiliser plus tard. **Préférer** :
>
> * soit passer une **chaîne VM** et déclarer le paramètre en `CSTR/WSTR` (le marshaller s’occupe de tout),
> * soit allouer avec `PTR_ALLOC` et y **copier** avec `MEM_WRITE` si tu as besoin d’un buffer persistant.

---

# Exemples pas à pas

## 1) Linux/macOS : `getpid()` et `getppid()`

```asm
; Charger libc et récupérer getpid / getppid
PUSHS "libc.so.6"          ; macOS: "libSystem.B.dylib"
HOST FFI_LIB_OPEN 1
STOREG 1

; --- getpid ---
LOADG 1
PUSHS "getpid"
HOST FFI_LIB_SYM 2
STOREG 2

PUSHI #0
HOST FFI_SIG_BEGIN 1
PUSHI #5                  ; I32 retour
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_RET 1

LOADG 2
PUSHI #0
HOST FFI_CALL 2
HOST PRINT 1              ; affiche PID

; --- getppid ---
LOADG 1
PUSHS "getppid"
HOST FFI_LIB_SYM 2
STOREG 3

PUSHI #0
HOST FFI_SIG_BEGIN 1
PUSHI #5                  ; I32 retour
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_RET 1

LOADG 3
PUSHI #0
HOST FFI_CALL 2
HOST PRINT 1              ; affiche PPID

HALT
```

## 2) `time(NULL)` (retour 64 bits sur x64)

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

; retour = I64
PUSHI #7
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_RET 1

; param = PTR (time_t*), on passe NULL -> 0
PUSHI #3
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1

LOADG 2
PUSHI #1
PUSHI #0
HOST FFI_CALL 3
HOST PRINT 1
HALT
```

## 3) `gethostname(char* name, size_t len)` (buffer OUT)

```asm
PUSHS "libc.so.6"
HOST FFI_LIB_OPEN 1
STOREG 1

LOADG 1
PUSHS "gethostname"
HOST FFI_LIB_SYM 2
STOREG 2

; signature: int gethostname(char* name, size_t len)
PUSHI #0
HOST FFI_SIG_BEGIN 1

; ret int
PUSHI #5
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_RET 1

; param1: PTR -> buffer
PUSHI #3
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1

; param2: size_t -> U64 (x64)
PUSHI #8
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1

; allouer un buffer 256
PUSHI #256
HOST PTR_ALLOC 1
STOREG 3

LOADG 2         ; func
PUSHI #2        ; nargs
LOADG 3         ; ptr buffer
PUSHI #256      ; longueur
HOST FFI_CALL 4 ; ret int (0=ok)
HOST PRINT 1

; lire le buffer en string (copie) et l'afficher
LOADG 3
PUSHI #256
HOST FFI_MEM_READ 2
HOST PRINT 1

; free
LOADG 3
HOST PTR_FREE 1
HALT
```

## 4) Windows : `MessageBoxW(NULL, L"Hello", L"mbc", 0)`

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

; ret int
PUSHI #5
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_RET 1

; params: HWND (PTR), LPCWSTR (WSTR), LPCWSTR (WSTR), UINT (U32)
PUSHI #3  ; PTR
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1

PUSHI #11 ; WSTR
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1

PUSHI #11 ; WSTR
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1

PUSHI #6  ; U32
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1

; Appel : (NULL, L"Hello", L"mbc", 0)
LOADG 2
PUSHI #4

PUSHI #0             ; NULL

PUSHS "Hello"
; IMPORTANT : ne PAS utiliser MAKE_WSTR (arène éphémère). Déclarer le param en WSTR suffit :
; le marshaller convertira la string VM UTF-8 -> UTF-16LE auto.
; Donc on passe directement la VM string :
; (aucune conversion manuelle ici)

PUSHS "mbc"

PUSHI #0             ; MB_OK = 0
HOST FFI_CALL 6
HALT
```

> Ici, on **déclare** les paramètres 2 & 3 en `WSTR`. Le marshaller convertit **automatiquement** les `VAL_STRING` VM (UTF-8) en UTF-16LE pour l’appel.

## 5) Lecture/écriture de champs de structure via offsets

Supposons (x86\_64 Linux) la structure C :

```c
struct timeval {
  long tv_sec;   // 8
  long tv_usec;  // 8
};
```

Offsets : `tv_sec @ 0`, `tv_usec @ 8`. On lit un buffer rempli par `gettimeofday`.

```asm
; Définir types
PUSHI #7                 ; I64
HOST FFI_TDEF_PRIMITIVE 1
STOREG 10                ; type i64 champ

; Allouer un bloc pour struct timeval
PUSHI #16
HOST PTR_ALLOC 1
STOREG 11                ; ptr_tv

; gettimeofday(struct timeval* tv, void* tz) -> int
PUSHS "libc.so.6"
HOST FFI_LIB_OPEN 1
STOREG 1

LOADG 1
PUSHS "gettimeofday"
HOST FFI_LIB_SYM 2
STOREG 2

PUSHI #0
HOST FFI_SIG_BEGIN 1
PUSHI #5                  ; retour int
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_RET 1

PUSHI #3                  ; param1: PTR (tv*)
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1

PUSHI #3                  ; param2: PTR (tz*)
HOST FFI_TDEF_PRIMITIVE 1
HOST FFI_SIG_PARAM 1

LOADG 2
PUSHI #2
LOADG 11                  ; tv*
PUSHI #0                  ; tz = NULL
HOST FFI_CALL 4
HOST PRINT 1              ; 0 si OK

; Lire tv_sec (offset 0) et tv_usec (offset 8)
LOADG 11
LOADG 10                  ; type I64
PUSHI #0
HOST FFI_STRUCT_GET 3
HOST PRINT 1              ; tv_sec

LOADG 11
LOADG 10
PUSHI #8
HOST FFI_STRUCT_GET 3
HOST PRINT 1              ; tv_usec

LOADG 11
HOST PTR_FREE 1
HALT
```

---

# Gérer plusieurs appels / signatures

* Tu peux **enchaîner** des appels en réutilisant la même signature si elle est identique.
* Si la fonction suivante **n’a pas la même signature**, relance `FFI_SIG_BEGIN` et redéclare tes `PARAM`/`RET`.
* `FFI_SIG_CLEAR` est utile pour repartir d’un état propre.

---

# Choisir le bon type

* **`size_t` / longueurs** : sur x64 → **U64**.
* **Pointeurs / handles** : **PTR**.
* **BOOL / bool natif** : souvent **I32/U32** (Windows : `BOOL` = `int` 32 bits).
* **Chaînes** :

  * vers **API POSIX** → `CSTR` (UTF-8)
  * vers **API Windows W** → `WSTR` (UTF-16LE attendu côté C)

---

# Lecture/écriture mémoire : quand et comment ?

* Pour les **buffers de sortie** :

  * alloue avec `PTR_ALLOC`, passe la **PTR** à la fonction, puis `FFI_MEM_READ` pour rapatrier et afficher.
  * libre avec `PTR_FREE` si nécessaire.
* **PEEK/POKE** ciblent des **scalaires** (1/2/4/8 octets) à une adresse précise.
* **Ne lis jamais** de mémoire que tu ne contrôles pas : risque de crash.

---

# Limites / Points d’attention

* **Arène temporaire** :

  * Réinitialisée à **chaque hostcall** et au **début de `FFI_CALL`**.
  * Évite `FFI_MAKE_CSTR/WSTR` pour fabriquer des pointeurs destinés à des appels ultérieurs.
  * Préfère des `VAL_STRING` + `CSTR/WSTR` **ou** `PTR_ALLOC` + `MEM_WRITE`.

* **Retours struct** par valeur : **non supportés**. Utiliser des retours **par pointeur** (l’API te remplit un buffer).

* **Offsets de struct** :

  * Ils **dépendent de la plate-forme** (taille/alignment de `long`, `size_t`, etc.).
  * Calcule-les pour ta cible (x64 Linux/Windows). Évite le portable “universel” si tu ne contrôles pas l’ABI.

* **Variadic** (`printf` & co) : non supportés (libffi sait faire, mais pas exposé ici).

* **Thread-safety** : la signature est **globale** (builder global). Évite les appels concurrents à la FFI dans plusieurs threads de VM (si jamais).

---

# Débogage & erreurs

* **8** imprimé par le runner = `BCERR_HOSTCALL`.

  * Causes communes : mauvais `nargs`, mauvais **type** (ex: param déclaré `I32` alors que l’API attend `PTR`), bibliothèque/symbole introuvable, ou overflow d’arène/allocations.
* **Check rapide** :

  1. `FFI_LIB_OPEN` → handle ≠ 0 ?
  2. `FFI_LIB_SYM` → funcptr ≠ 0 ?
  3. Signature **OK** (nb de params, kinds) ?
  4. `FFI_CALL` → `nargs` = nb params ? Types des **valeurs** poussées cohérents (strings pour `CSTR/WSTR`, entiers pour `PTR/I64/...`) ?

---

# Recettes courantes

* **strlen(const char*) → size\_t*\* (x64 → U64) :

  ```asm
  PUSHS "libc.so.6" ; open + sym "strlen"...
  ; ret = U64, 1 param CSTR
  PUSHS "hello"
  ; Appel → affiche 5
  ```

* **malloc / free** :

  ```asm
  ; malloc(size_t) -> PTR
  ; free(void*) -> void
  ; typiquement: ret=PTR, param=U64 pour malloc ; ret=void, param=PTR pour free
  ```

* **memset / memcpy** :

  ```asm
  ; memset(void*, int, size_t) -> PTR
  ; memcpy(void*, const void*, size_t) -> PTR
  ; Alloue deux buffers, remplit, copie, lit via MEM_READ.
  ```

* **APIs Windows HANDLE/LPVOID/LPWSTR** :

  * `HANDLE`, `LPVOID` → **PTR**
  * `LPCWSTR/LPWSTR` → **WSTR** (déclare param en `WSTR`, passe une string VM UTF-8)

---

# Règles d’or

1. **Déclare correctement** les types : un seul mauvais kind suffit à tout faire planter.
2. **PTR pour tous les handles**.
3. **Chaînes** : `CSTR` pour POSIX, `WSTR` pour les fonctions “W” Windows.
4. **Buffers OUT** : `PTR_ALLOC` + `MEM_READ`.
5. **Offsets struct** : vérifie sur la cible (x64 Linux ≠ x86 Linux ≠ Windows parfois).
6. **Évite `FFI_MAKE_CSTR/WSTR`** (pointeurs temporaires) ; préfère passer des `VAL_STRING` + kinds `CSTR/WSTR`.
7. **Nettoie** (`PTR_FREE`) ce que tu alloues si l’API ne le fera pas.

---

Si tu veux, je peux aussi te préparer une **petite bibliothèque d’exemples** (strlen/malloc/memcpy/gethostname/gettimeofday/MessageBoxW) sous forme de bytecodes `.bc` commentés pour servir de “carnet de recettes” prêt à l’emploi.
