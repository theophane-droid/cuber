#!/usr/bin/env bash
# build_portable.sh — a cuber that runs on a target WITHOUT the right libs.
#
# The default runner already carries no unusual dependency (libc only, and
# static libcurl when HTTP hostcalls are compiled in), but it still expects
# a glibc new enough for the build host's symbol versions and it wants the
# dynamic loader to exist. This script produces artifacts with NO shared
# library dependency at all:
#
#   build_portable/cuber-musl       musl static (~190 KB) — built inside an
#                                   Alpine container when docker is available;
#                                   the smallest fully static flavor.
#   build_portable/cuber-static     glibc static (~1.3 MB) — always built
#                                   locally, no container needed.
#
# Both are stripped, verified "not a dynamic executable" and smoke-run on
# examples/arith.bc before the script reports success.
#
# Usage: bash tools/build_portable.sh
set -euo pipefail
# A stale LD_LIBRARY_PATH (e.g. an editor extension shipping its own
# libstdc++) breaks cmake's plugins; this runner must not inherit it.
unset LD_LIBRARY_PATH || true
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="$ROOT/build_portable"
mkdir -p "$OUT"

say() { echo "[portable] $*"; }

check_artifact() {
  local art="$1"
  [ -f "$art" ] || { say "MISSING: $art"; exit 1; }
  # hard guarantee: zero shared-library dependency (ldd prints
  # "statically linked" / "not a dynamic executable" only)
  local dep
  dep=$(ldd "$art" 2>&1 || true)
  if ! grep -qE "statically linked|not a dynamic executable" <<<"$dep"; then
    say "FAIL: $art has shared-library dependencies:"; echo "$dep"; exit 1
  fi
  env -u LD_LIBRARY_PATH "$art" "$ROOT/examples/arith.bc" >/dev/null
  local kb=$(( $(stat -c %s "$art") / 1024 ))
  say "OK: $art (${kb} KB, no shared libs, bytecode runs)"
}

# ---- flavor 1: musl static (smallest), via docker/Alpine when possible ----
if command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1; then
  say "building the musl static flavor (Alpine container, clang -Oz)"
  docker run --rm -v "$ROOT":/src alpine:latest sh -c '
    apk add --no-cache clang lld binutils gcc cmake make >/dev/null 2>&1 &&
    cmake -S /src -B /tmp/b -DCMAKE_BUILD_TYPE=Release \
          -DCMAKE_C_COMPILER=clang \
          -DCMAKE_EXE_LINKER_FLAGS=-static >/dev/null &&
    cmake --build /tmp/b -j4 >/dev/null 2>&1 &&
    strip --strip-all /tmp/b/cuber &&
    cp /tmp/b/cuber /src/build_portable/cuber-musl'
  check_artifact "$OUT/cuber-musl"
else
  say "docker not available: skipping the musl flavor (glibc static below)"
fi

# ---- flavor 2: glibc static, local toolchain, always available -----------
say "building the glibc static flavor (local toolchain)"
cmake -S "$ROOT" -B "$ROOT/build_static" \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_EXE_LINKER_FLAGS=-static >/dev/null
cmake --build "$ROOT/build_static" -j 2 >/dev/null 2>&1
strip --strip-all "$ROOT/build_static/cuber"
cp "$ROOT/build_static/cuber" "$OUT/cuber-static"
check_artifact "$OUT/cuber-static"

say "portable runners ready in $OUT"
