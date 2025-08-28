# Build, CMake & libffi

## Dépendances

- Toolchain C (gcc/clang/MSVC)
- CMake ≥ 3.10
- libffi (headers + libs)
- Linux : `pkg-config` — Windows : vcpkg/MSYS2

## Lien libffi

### Dynamique (recommandé simple)

- `find_package(PkgConfig)` + `pkg_check_modules(LIBFFI libffi)`
- `target_link_libraries(bcvm ${LIBFFI_LIBRARIES})`
- + Petit binaire / – Dépendance runtime

### Statique

- Avoir `libffi.a` + includes
- Sous Linux : `-Wl,-Bstatic -lffi -Wl,-Bdynamic -ldl -lpthread` (selon distro)

## Installation libffi

- Debian/Ubuntu : `sudo apt-get install libffi-dev`
- Fedora : `sudo dnf install libffi-devel`
- Arch : `sudo pacman -S libffi`
- macOS (Homebrew) : `brew install libffi` + chemins include/lib
- Windows : `vcpkg install libffi` ou MSYS2

## Flags recommandés

- Compilation : `-Os -fdata-sections -ffunction-sections`
- Linker : `-Wl,--gc-sections`
- Windows : ajouter `ws2_32` pour le réseau.

## CLI (binaire bcvm)

Voir `security_policy.md` pour les options `allow_*`, `fs_root`, `max_steps`.
