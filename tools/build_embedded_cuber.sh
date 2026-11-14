#!/usr/bin/env bash
set -euo pipefail

if [ $# -lt 1 ]; then
  echo "Usage: $0 path/to/payload_module.bc [build_dir]" >&2
  echo "The payload must be module-style (ends with RET)." >&2
  exit 1
fi

PAYLOAD="$1"
BUILD_DIR="${2:-build-embed}"

cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release \
  -DBCVM_EMBED_PAYLOAD=ON \
  -DBCVM_EMBED_PAYLOAD_PATH="$PAYLOAD"
cmake --build "$BUILD_DIR"

echo "Built: $BUILD_DIR/cuber"
