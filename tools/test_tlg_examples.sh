#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}" )/.." && pwd)"
cd "$ROOT"

echo "[tlg] compiling examples/*.tlg"
for f in examples/*.tlg; do
  out="${f%.tlg}.bc"
  python3 tools/taramis_lang.py "$f" -o "$out" >/dev/null
done
echo "[tlg] compile OK"

echo "[run] hello"
./build/mbc examples/lang_v1_hello.bc

echo "[run] mem+bytes smoke"
./build/mbc examples/lang_v1_mem_bytes_smoke.bc

echo "[run] structs smoke"
./build/mbc examples/lang_v1_structs_smoke.bc

echo "[run] endian (BE)"
./build/mbc examples/lang_v1_endian_be.bc

echo "[run] dyn import (file)"
./build/mbc examples/lang_v1_dyn_import_file.bc

echo "[run] checkpoints (rollback)"
./build/mbc examples/lang_v1_ckpt_rollback.bc

if [[ "$(./build/mbc examples/lang_v1_linux_getcwd.bc 2>/dev/null | head -n 1 || true)" == *"linux-only"* ]]; then
  :
fi

if [[ "$(uname -s | tr '[:upper:]' '[:lower:]')" == linux* ]]; then
  echo "[run] linux getcwd (requires BCVM_ALLOW_FFI=1)"
  BCVM_ALLOW_FFI=1 ./build/mbc examples/lang_v1_linux_getcwd.bc
fi

if [[ "$(uname -s | tr '[:upper:]' '[:lower:]')" == linux* ]]; then
  echo "[run] hook getpid (FFI dispatch hook)"
  BCVM_ALLOW_FFI=1 ./build/mbc examples/lang_v1_hook_getpid.bc
  echo "[run] hook sleep self-encrypt (sleep obfuscation)"
  BCVM_ALLOW_FFI=1 ./build/mbc examples/lang_v1_hook_sleep_encrypt.bc
fi

echo "[done]"
