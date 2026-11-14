#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}" )/.." && pwd)"
cd "$ROOT"

echo "[cube] compiling examples/*.cube"
for f in examples/*.cube; do
  out="${f%.cube}.bc"
  python3 tools/cube_lang.py "$f" -o "$out" >/dev/null
done
echo "[cube] compile OK"

echo "[run] hello"
./build/cuber examples/lang_v1_hello.bc

echo "[run] mem+bytes smoke"
./build/cuber examples/lang_v1_mem_bytes_smoke.bc

echo "[run] structs smoke"
./build/cuber examples/lang_v1_structs_smoke.bc

echo "[run] endian (BE)"
./build/cuber examples/lang_v1_endian_be.bc

echo "[run] dyn import (file)"
./build/cuber examples/lang_v1_dyn_import_file.bc

echo "[run] checkpoints (rollback)"
./build/cuber examples/lang_v1_ckpt_rollback.bc

if [[ "$(./build/cuber examples/lang_v1_linux_getcwd.bc 2>/dev/null | head -n 1 || true)" == *"linux-only"* ]]; then
  :
fi

if [[ "$(uname -s | tr '[:upper:]' '[:lower:]')" == linux* ]]; then
  echo "[run] linux getcwd (requires BCVM_ALLOW_FFI=1)"
  BCVM_ALLOW_FFI=1 ./build/cuber examples/lang_v1_linux_getcwd.bc
fi

if [[ "$(uname -s | tr '[:upper:]' '[:lower:]')" == linux* ]]; then
  echo "[run] hook getpid (FFI dispatch hook)"
  BCVM_ALLOW_FFI=1 ./build/cuber examples/lang_v1_hook_getpid.bc
  echo "[run] hook sleep self-encrypt (sleep obfuscation)"
  BCVM_ALLOW_FFI=1 ./build/cuber examples/lang_v1_hook_sleep_encrypt.bc
fi

echo "[done]"
