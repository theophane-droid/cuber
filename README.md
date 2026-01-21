# MBC / BCVM

MBC ("BCVM") is a small portable bytecode VM written in C.

It provides:

- A compact stack-based VM executing `.bc` bytecode
- A minimal assembler (`.bcasm`) to build bytecode programs
- A host layer (optional) for I/O, files, networking, processes, HTTP/WebSocket
- A **managed memory layer** (BYTES + MEM handles) to build native-compatible layouts safely

## Build (Linux/macOS)

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/mbc examples/arith.bc
```

Debug build (extra logs to stderr):

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBCVM_DEBUG=ON
cmake --build build
```

## Build (Windows / MinGW)

Install dependencies (example with Chocolatey):

```powershell
choco install cmake pkgconfiglite mingw make git -y
```

Then:

```powershell
cmake -G "MinGW Makefiles" -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

## Cross-compile to Windows from Linux (MinGW-w64)

See `docs/build_and_linking.md` for details. Quick example:

```sh
cmake -S . -B build-win64 \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake \
  -DCMAKE_BUILD_TYPE=Release \
  -DBCVM_ENABLE_CURL=OFF
cmake --build build-win64
```

## Assemble bytecode

```sh
python3 tools/bcasm.py examples/processentry32w_pack.bcasm -o examples/processentry32w_pack.bc --globals 8
./build/mbc examples/processentry32w_pack.bc
```

## Alternative build (Makefile)

```sh
make
./bcvm examples/arith.bc
```

## Documentation

The repository documentation lives in `docs/`.

To render it as a static website using **Hugo**, see `docs/README.md`.

## MBC1 (Python-subset compiler)

```sh
python3 tools/mbc1.py examples/lang_v1_hello.mbc1 -o examples/lang_v1_hello.bc -S
./build/mbc examples/lang_v1_hello.bc
```

## Runner bootstrap mode

Run an embedded bootstrap program and import an external payload as procedure id `1`:

```sh
./build/mbc --program program.bc
```

This is useful for deploying a single executable and swapping a pre-recorded bytecode payload at runtime.
