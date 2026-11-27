---
title: "Building (CMake) & linking notes"
---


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

## Build profiles: the FOUR `build.sh` profiles

The simple, tested surface is `./build.sh <linux|win> <debug|release>` (see
the top of this document). Under the hood each profile maps to one CMake
configuration under `build/<plat>-<type>/`:

- **debug** = `-DCMAKE_BUILD_TYPE=Debug -DBCVM_ENABLE_DEBUG_API=ON` — also
  builds the shared library consumed by the Python debugger
  (`tools/bcdbg_rt.py`).
- **release** = `-DCMAKE_BUILD_TYPE=Release` + `BCVM_SIZEOPT` — the shipped
  profile (size-optimized).

The legacy directories hard-coded in `tools/test_nonregression.sh`
(`build/`, `build_small/`, `build_win/`, `build_win_small/`) still work for
that regression suite only; do not use them for deliveries.

## Shared library build (compile the VM as a lib)

Every target now produces a shared library next to the runner — this is the
"compile as a lib" artifact, consumed by the Python debugger and by any C
host that wants to embed the VM:

- Linux: `build/<profile>/libcuber.so` (28 exported symbols via `BCVM_API`)
- Windows: `build/<profile>/cuber.dll` (+ import lib `cuber.dll.a`)

The public API is the annotated set in `include/bcvm.h` (`vm_create`,
`bc_load_file`, `host_create`, `policy_*`, `value_*`, `bcvm_gbl_clear`, ...).
Link against it from any C host:

```c
#include "bcvm.h"   // BCVM_API-marked prototypes
BcvmVM     *vm = vm_create();
BcvmBc      *bc = bc_load_file("module.bc");
BcvmHostCtx *hc = host_create("myhost");
// ... bcvm_run / value access
```

```sh
gcc app.c -Iinclude -Lbuild/linux-release -lcuber -o app
```

## Windows service exe (compile as an exe service)

Windows builds build `cuber.exe` as a **native SCM service** when
`BCVM_ENABLE_SERVICE=ON` (default ON on WIN32 — the old 30s kill-1053
non-service trick is no longer needed for LocalSystem persistence):

- Run with arguments → normal console runner (module `.bc` path, etc.).
- Run with **no arguments** → binary with an embedded payload
  (`BCVM_EMBED_PAYLOAD=ON`) tries `StartServiceCtrlDispatcherA` first and
  runs the embedded payload **inside the service** (START_PENDING → RUNNING,
  → STOPPED when the bytecode finishes). If the dispatcher is not
  available (console run), it falls back to the plain embedded-payload run.
- The dispatched service name defaults to `cuber`; override per-binary with
  `-DBCVM_SVC_NAME="mysvc"` (the `sc create <name>` must match it).

```sh
./build.sh win release embed=agent.bc                    # -DBCVM_SVC_NAME=cuber
sc.exe create cuber binpath= "C:\path\cuber.exe" start= demand obj= LocalSystem
sc.exe start cuber     # embedded bytecode runs as LocalSystem agent
sc.exe query cuber     # STOPPED (exit 0) when the bytecode exits cleanly
```

Service note: the stop handler reports STOP_PENDING then exits the process —
there is no preemptive VM interrupt; long-running embedded agent payloads
just keep the service in the RUNNING state until the bytecode itself exits.
To change a service's bytecode, redeploy the binary (or have the embedded
bytecode `bg`-loop and reload hot-config).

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

- `-DBCVM_ENABLE_SERVICE=ON|OFF` (default: ON on Windows, OFF elsewhere)
  Builds the Windows exe as a native SCM service (StartServiceCtrlDispatcherA
  when run with no arguments; console fallback otherwise). See the
  "Windows service exe" section above. `-DBCVM_SVC_NAME=<name>` sets the
  dispatched service name (default `cuber`).

- `BCVM_ENABLE_DEBUG_API` is ON in **all four profiles** (the shared library
  `libcuber.so` / `cuber.dll` is built everywhere and is the "compile as a
  lib" artifact; the debug API symbols are part of it).

See `embedded_payload.md` for details.

## Build example

This way you can build cuber with an embedded bytecode :

```bash
mkdir build && cd build
cmake -DBCVM_ENABLE_CURL=ON -DBCVM_EMBED_PAYLOAD=ON -DBCVM_EMBED_PAYLOAD_PATH=examples/config.bc ..
make
```
