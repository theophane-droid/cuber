# Build, CMake & libcurl

## Dépendances

- Toolchain C (gcc/clang/MSVC)
- CMake ≥ 3.10
- libcurl (headers + libs) — pour HTTP/HTTPS

### Installer libcurl

- Debian/Ubuntu : `sudo apt install libcurl4-openssl-dev`
- Fedora/RHEL : `sudo dnf install libcurl-devel`
- Arch : `sudo pacman -S curl`
- macOS (Homebrew) : `brew install curl`
- Windows : vcpkg `vcpkg install curl` ou MSYS2 `mingw-w64-x86_64-curl`

## Flags recommandés

- Compilation : `-Os -fdata-sections -ffunction-sections`
- Linker : `-Wl,--gc-sections`
- Windows : ajouter `ws2_32` pour le réseau.

## CLI (binaire mbc)

Voir `security_policy.md` pour les options `allow_*`, `fs_root`, `max_steps`.
