# Building (CMake) & linking notes

## The simple build surface: `build.sh` — 4 profiles

The supported builds are exactly FOUR profiles, all linking DYNAMIC libraries
only (smallest binaries; HTTP(S) via the system `libcurl` on Linux, via native
`winhttp.dll` on Windows):

    ./build.sh linux release            # build/linux-release/cuber   (~80 KB)
    ./build.sh linux debug              # build/linux-debug/cuber     (debug API on)
    ./build.sh win   release            # build/win-release/cuber.exe (~85 KB)
    ./build.sh win   debug              # build/win-debug/cuber.exe

Optionally ship a bytecode INSIDE the binary (runs with no arguments):

    ./build.sh linux release embed=agents/cube_agent.bc
    ./build.sh win   release embed=payload.bc

Everything else (CMake options below) still works for experimentation, but
these four are the tested, documented profiles. Note: libcurl is linked
DYNAMICALLY everywhere now (the old "force static libcurl in Release" option
is gone - a static 1.2 MB curl build bought nothing on the wire and was
blocked by Defender ML heuristics on real Windows targets).


BCVM builds on Windows and Linux. Some host features depend on optional system libraries.

## Dependencies

- C toolchain (gcc/clang/MSVC)
- CMake >= 3.10
- libcurl (headers + library) for `HOST_HTTP_REQUEST` (optional, **disabled by default**)
- nothing else on Windows: the native WinHTTP backend (winhttp.dll) covers
  the HTTP hostcalls when libcurl is off (see below)

### Enable HTTP hostcalls (libcurl)

`HOST_HTTP_REQUEST` is compiled only if you enable it:

```sh
cmake -S . -B build -DBCVM_ENABLE_CURL=ON
```

You also need libcurl headers + libraries.

### HTTP hostcalls on Windows without libcurl (WinHTTP)

On Windows builds the HTTP hostcalls have a native backend that uses
`winhttp.dll` (system DLL, no external dependency):

- default: **ON when building for Windows with `BCVM_ENABLE_CURL=OFF`**
  (`-DBCVM_ENABLE_WINHTTP=OFF` disables it)
- same semantics as the libcurl backend (full URL, method, body, headers,
  insecure-TLS policy honored via the WinHTTP security flags)
- with the backend on, `BCVM_ENABLE_CURL=OFF` cross builds still get working
  `https` beacon support at no size cost (winhttp is an import, not a link-in)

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

- `BCVM_ENABLE_CURL=OFF` is recommended for cross builds unless you provide a matching curl SDK;
  the WinHTTP backend covers HTTP/HTTPS there by default.
- The produced binary `build-win64/cuber.exe` links only against the system
  DLLs (ws2_32, winhttp via the static import libs), no extra runtime dependencies.
- The cross-build is exercised by the test workflow and produces no
  warnings; a Windows fault-guard/agent smoke test under Wine is included
  (`examples/nativeffi_pack/windows_ffi_fault_guard.cube`, the agent).
- FFI is enabled by default everywhere; gate it off with `BCVM_ALLOW_FFI=0` (see `host_api.md`).

## Recommended flags

- Compile: `-Os -fdata-sections -ffunction-sections -fno-unwind-tables -fno-asynchronous-unwind-tables`
- Link: `-Wl,--gc-sections -s`

`BCVM_SIZEOPT` (default `ON`) adds the extra Release-only flags that make the
smallest working binary:

- ELF: `-fno-ident -Wl,--build-id=none` always; with clang additionally
  `-Oz -fuse-ld=lld -Wl,--icf=all`. The per-TU `-Oz` codegen is the single
  biggest win (~7 KiB off the interpreter); it beats the previous
  `-flto` route because lld's LTO plugin only accepts `O0-O3` codegen
  (no `Os`/`Oz`), so LTO could not keep the size-oriented codegen.
  Identical code folding still comes from lld at link time.
- MinGW PE: only `-fno-ident`. Lowering `--file-alignment` below the default
  512 saves ~700 bytes but produced loaders-mangled binaries in testing
  (crash under Wine); it is deliberately NOT used.

Set `-DBCVM_SIZEOPT=OFF` if your linker does not understand one of these
options.

## Binary size (the goal: smallest working engine)

Measured with `BCVM_ENABLE_CURL=OFF`, default feature set, no embedded payload:

| Target                    | Toolchain                     | Size (bytes) |
|---------------------------|-------------------------------|--------------|
| Linux x86_64              | gcc, Release                   | 72,392       |
| Linux x86_64              | clang, -Oz (SIZEOPT, small)   | 64,664       |
| Windows x64 (cross, MinGW)| x86_64-w64-mingw32-gcc        | 81,408       |

To get the smallest Linux binary, configure with clang:

```sh
CC=clang cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Remaining size is dominated by `vm_step_once` (the interpreter dispatch loop),
`host_call` (the hostcall switch) and the CLI usage text in `main`, i.e. the
features themselves. Linking libcurl in (`BCVM_ENABLE_CURL=ON`) adds several
hundred KiB because of its dependency tree.

## Build profiles (only two are maintained)

- `build/` — Debug: dev/debugger API, all hostcalls, example suite. Build with
  `-DCMAKE_BUILD_TYPE=Debug -DBCVM_ENABLE_DEBUG_API=ON`.
- `build_small/` — the delivery profile, the one the operator exigence of
  < 100 KB is enforced on:

```sh
CC=clang cmake -S . -B build_small -DCMAKE_BUILD_TYPE=Release \
    -DBCVM_SIZEOPT=ON -DBCVM_ENABLE_CURL=OFF -DBCVM_ENABLE_PROCESS=OFF \
    -DBCVM_ENABLE_DEBUG_API=OFF
cmake --build build_small -j
```

Other flavors (plain Release, fully static, musl-in-container) are no longer
produced; the regression suite builds and runs `build/cuber` (Debug) and
`build_small/cuber` (delivery).

## Windows cross-build

The same two profiles are cross-compiled for Windows from a Linux host with
MinGW-w64, using `tools/build_win.sh`:

```sh
bash tools/build_win.sh x86_64 --smoke   # build_win/ (Debug) + build_win_small/ (< 100 KB), wine smoke
bash tools/build_win.sh i686              # 32-bit flavor
```

The battery cross-compiles both profiles whenever `x86_64-w64-mingw32-gcc` is
installed, enforces the < 100 KB exigence on `build_win_small/cuber.exe` and
smoke-tests it under Wine. Windows builds are already portable by
construction: the MinGW cross-build links only system DLLs (KERNEL32, WS2_32,
...), which every Windows box has.

Windows networking often requires linking `ws2_32` (handled in the CMake configuration).

Manually, without the script:

```sh
cmake -S . -B build_win -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake \
      -DCMAKE_BUILD_TYPE=Debug -DBCVM_ENABLE_DEBUG_API=ON
cmake --build build_win -j
```

## CLI

See `security_policy.md` for `allow_*`, `fs_root`, `max_steps`, and other runtime restrictions.

## Optional build flags

- `-DBCVM_ENABLE_CURL=ON|OFF` (default: OFF)
  Enables libcurl-based HTTP hostcalls (`HOST_HTTP_REQUEST`).

- `-DBCVM_ENABLE_WINHTTP=ON|OFF` (default: ON when building for Windows
  without libcurl, OFF otherwise)
  Enables the native WinHTTP backend for the HTTP hostcalls (Windows only).
  libcurl takes precedence when both are enabled.

- `-DBCVM_EMBED_PAYLOAD=ON|OFF` (default: OFF)
  Embeds a payload `.bc` **module** into the `cuber` runner. When enabled and `cuber` is executed
  with **no arguments**, it runs the embedded payload automatically.

- `-DBCVM_EMBED_PAYLOAD_PATH=/path/to/payload.bc`
  Path to the payload `.bc` to embed (required when `BCVM_EMBED_PAYLOAD=ON`).

See `embedded_payload.md` for details.

## Build example

This way you can build cuber with an embedded bytecode :

```bash
mkdir build && cd build
cmake -DBCVM_ENABLE_CURL=ON -DBCVM_EMBED_PAYLOAD=ON -DBCVM_EMBED_PAYLOAD_PATH=examples/config.bc ..
make
```
