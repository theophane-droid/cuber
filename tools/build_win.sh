#!/usr/bin/env bash
# Cross-compile the two maintained profiles for Windows (MinGW-w64).
#   build_win/        Debug (debug API on)
#   build_win_small/ Release + SIZEOPT (delivery, size exigence < 100 KB)
# Usage: tools/build_win.sh [x86_64|i686] [--smoke]
#   --smoke runs the small profile's cuber.exe on a hello bytecode under
#   Wine (only useful on a Linux build host with wine installed).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

ARCH="${1:-x86_64}"
SMOKE=0
for a in "$@"; do
  [[ "$a" == "--smoke" ]] && SMOKE=1
  [[ "$a" == "x86_64" || "$a" == "i686" ]] && ARCH="$a"
done

TC="$ROOT/cmake/toolchains/mingw-w64-${ARCH}.cmake"
if [[ ! -f "$TC" ]]; then
  echo "[win] FAIL: no toolchain file $TC" >&2
  exit 1
fi
if ! command -v "${ARCH}-w64-mingw32-gcc" >/dev/null 2>&1; then
  echo "[win] FAIL: ${ARCH}-w64-mingw32-gcc not installed (apt install gcc-mingw-w64)" >&2
  exit 1
fi

say(){ echo "[win] $*"; }

say "cross-compile Debug (build_win/, arch $ARCH)"
cmake -S . -B build_win -DCMAKE_BUILD_TYPE=Debug -DBCVM_ENABLE_DEBUG_API=ON \
      -DCMAKE_TOOLCHAIN_FILE="$TC" >/dev/null
cmake --build build_win -j 2 >/dev/null

say "cross-compile small (build_win_small/, SIZEOPT)"
cmake -S . -B build_win_small -DCMAKE_BUILD_TYPE=Release \
      -DBCVM_SIZEOPT=ON -DBCVM_ENABLE_CURL=OFF -DBCVM_ENABLE_PROCESS=OFF \
      -DBCVM_ENABLE_DEBUG_API=OFF -DCMAKE_TOOLCHAIN_FILE="$TC" >/dev/null
cmake --build build_win_small -j 2 >/dev/null

sz=$(stat -c %s build_win_small/cuber.exe)
if (( sz >= 102400 )); then
  echo "[win] FAIL: build_win_small/cuber.exe is ${sz} bytes (exigence: < 102400)" >&2
  exit 1
fi
say "OK: build_win/cuber.exe (Debug) and build_win_small/cuber.exe (${sz} bytes < 100 KB)"

if (( SMOKE )) && command -v wine >/dev/null 2>&1; then
  say "wine smoke test (hello bytecode)"
  out="$(WINEDEBUG=-all timeout 60 wine build_win_small/cuber.exe examples/lang_v1_hello.bc 2>/dev/null)"
  [[ "$out" == *"42"* ]] || { echo "[win] FAIL: wine smoke output: $out" >&2; exit 1; }
  say "OK: cuber.exe runs under wine ($out)"
fi
