# Native-FFI pack (examples)

Dossier : `examples/nativeffi_pack/`

Ce pack sert de base pour des usages debug/EDR dans la VM :
- exemples Linux **exécutables** (safe)
- exemples Windows **compilables** (exécution Windows)
- bindings-only pour des APIs sensibles

## Linux

- `linux_getcwd_auto.mbc1`
  - `extern("char* getcwd(char* buf, size_t size)")` en mode auto
  - retour `str`

- `linux_readlink_self_exe.mbc1`
  - `readlink` en mode raw (readlink ne null-terminate pas)
  - decode via `enc.utf8_to_str(b, 0, n)`

- `pointers_demo.mbc1`
  - montre le modèle `T*` / `T**` avec `mem.new` + `mem.ptr` + `mem.get_le`/`mem.set_le`

## Windows

- `windows_process_image_name.mbc1`
  - `OpenProcess` raw
  - `QueryFullProcessImageNameW` auto (OUT WSTR+size) → retourne `str`

- `windows_token_info_blob.mbc1`
  - `GetTokenInformation` auto (size-query-then-alloc) → retourne `bytes`
  - parsing minimal de `TOKEN_ELEVATION` (DWORD)

- `windows_createfile_readonly.mbc1`
  - `CreateFileW` raw (mais conversion automatique de `LPCWSTR` si vous passez un `str`)

- `windows_edr_bindings_only.mbc1`
  - **bindings seulement**, sans exemple d'utilisation
  - contient notamment : `VirtualAllocEx`, `WriteProcessMemory`, `CreateRemoteThread`, `NtMapViewOfSection`

## Pointeurs : patterns rapides

### `u32*` (pointeur vers int)

```python
out = mem.new(4)
mem.set_le(out, 0, 4, 123)
ok = SomeApi(mem.ptr(out))
val = mem.get_le(out, 0, 4)
```

### `T**` (pointeur de pointeur)

```python
slot = mem.new(sys.ptr_size())
mem.set_le(slot, 0, sys.ptr_size(), 0)
ok = SomeApiThatWritesPointer(mem.ptr(slot))
p = mem.get_le(slot, 0, sys.ptr_size())
```
