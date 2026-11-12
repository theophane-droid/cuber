---
title: "Building (CMake) & linking notes"
---


BCVM builds on Windows and Linux. Some host features depend on optional system libraries.

## Dependencies

- C toolchain (gcc/clang/MSVC)
- CMake >= 3.10
- libcurl (headers + library) for `HOST_HTTP_REQUEST` (optional, **disabled by default**)

### Enable HTTP hostcalls (libcurl)

`HOST_HTTP_REQUEST` is compiled only if you enable it:

```sh
cmake -S . -B build -DBCVM_ENABLE_CURL=ON
```

You also need libcurl headers + libraries.

### Install libcurl

- Debian/Ubuntu: `sudo apt install libcurl4-openssl-dev`
- Fedora/RHEL: `sudo dnf install libcurl-devel`
- Arch: `sudo pacman -S curl`
- macOS (Homebrew): `brew install curl`
- Windows: vcpkg (`vcpkg install curl`) or MSYS2 (`mingw-w64-x86_64-curl`)

## Cross-compiling to Windows (MinGW-w64)

This repo ships CMake toolchain files:

- `cmake/toolchains/mingw-w64-x86_64.cmake`
- `cmake/toolchains/mingw-w64-i686.cmake`

On Linux, install MinGW-w64 (package name varies), then:

```sh
cmake -S . -B build-win64 \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake \
  -DCMAKE_BUILD_TYPE=Release \
  -DBCVM_ENABLE_CURL=OFF
cmake --build build-win64
```

Notes:

- `BCVM_ENABLE_CURL=OFF` is recommended for cross builds unless you provide a matching curl SDK.
- The produced binary `build-win64/mbc.exe` links only against the system
  DLLs (ws2_32 via the static import lib) — no extra runtime dependencies.
- The cross-build is exercised by the test workflow and produces no
  warnings; a Windows fault-guard/agent smoke test under Wine is included
  (`examples/nativeffi_pack/windows_ffi_fault_guard.mbc1`, the agent).
- On Windows, dynamic FFI is gated by `BCVM_ALLOW_FFI=1` (see `host_api.md`).

## Recommended flags

- Compile: `-Os -fdata-sections -ffunction-sections`
- Link: `-Wl,--gc-sections`

Windows networking often requires linking `ws2_32` (handled in the CMake configuration).

## CLI

See `security_policy.md` for `allow_*`, `fs_root`, `max_steps`, and other runtime restrictions.

## Optional build flags

- `-DBCVM_ENABLE_CURL=ON|OFF` (default: OFF)
  Enables libcurl-based HTTP hostcalls (`HOST_HTTP_REQUEST`).

- `-DBCVM_EMBED_PAYLOAD=ON|OFF` (default: OFF)
  Embeds a payload `.bc` **module** into the `mbc` runner. When enabled and `mbc` is executed
  with **no arguments**, it runs the embedded payload automatically.

- `-DBCVM_EMBED_PAYLOAD_PATH=/path/to/payload.bc`
  Path to the payload `.bc` to embed (required when `BCVM_EMBED_PAYLOAD=ON`).

See `embedded_payload.md` for details.

## Build example

This way you can build mbc with an embedded bytecode :

```bash
mkdir build && cd build
cmake -DBCVM_ENABLE_CURL=ON -DBCVM_EMBED_PAYLOAD=ON -DBCVM_EMBED_PAYLOAD_PATH=examples/config.bc ..
make
```
