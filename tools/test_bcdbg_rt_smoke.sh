#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build_dbg"

rm -rf "$BUILD"
cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Debug -DBCVM_ENABLE_DEBUG_API=ON -DBCVM_ENABLE_CURL=OFF >/dev/null
cmake --build "$BUILD" -j 4 >/dev/null

# Build a trivial program (already present) and run a few hostcalls via the debugger API.
BC="$ROOT/examples/arith.bc"
if [ ! -f "$BC" ]; then
  echo "Missing example bytecode: $BC" >&2
  exit 1
fi

python3 "$ROOT/tools/bcdbg_rt.py" "$BC" --build-dir "$BUILD" --lib "$BUILD/libbcvm_shared.so" <<'EOF'
:h TIME_MS
:h SYS_PTR_SIZE
:h MEM_NEW 16
:q
EOF

echo "[ok] bcdbg_rt smoke"
