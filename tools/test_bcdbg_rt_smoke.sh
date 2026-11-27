#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"

# Reuse the Debug build produced by tools/test_nonregression.sh.
# (Much faster than reconfiguring/rebuilding from scratch.)
BUILD="$ROOT/build"

# the CMake shared target is output as cuber (libcuber.so / cuber.dll);
# accept the older bcvm_shared names for pre-rename builds
SHARED_LIB="$BUILD/libcuber.so"
[ -f "$SHARED_LIB" ] || SHARED_LIB="$BUILD/cuber.dll"
[ -f "$SHARED_LIB" ] || SHARED_LIB="$BUILD/libbcvm_shared.so"

if [ ! -f "$BUILD/cuber" ] || [ ! -f "$SHARED_LIB" ]; then
  echo "Missing Debug build artifacts in $BUILD (run tools/test_nonregression.sh)" >&2
  exit 1
fi

# Build a trivial program (already present) and run a few hostcalls via the debugger API.
BC="$ROOT/examples/arith.bc"
if [ ! -f "$BC" ]; then
  echo "Missing example bytecode: $BC" >&2
  exit 1
fi

python3 "$ROOT/tools/bcdbg_rt.py" "$BC" --build-dir "$BUILD" --lib "$SHARED_LIB" <<'EOF'
:h TIME_MS
:h SYS_PTR_SIZE
:h MEM_NEW 16
:q
EOF

echo "[ok] bcdbg_rt smoke"
