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

echo "[run+assert] scoping V2 (locals, release-on-return)"
scope_out=$(./build/cuber examples/lang_v2_scope.bc)
scope_assert() {  # <needle> <meaning>
  if [[ "$scope_out" != *"$1"* ]]; then
    echo "[scope] FAIL: expected '$2' in output: $scope_out"; exit 1
  fi
}
scope_assert "fill_a 32" "same-name locals fill_a"
scope_assert "fill_b 40" "same-name locals fill_b"
scope_assert "fill_a again 32" "re-entry clean"
scope_assert "bump 3 -> 6" "single-function local"
scope_assert "count_up 1 fresh" "first call inits its local"
scope_assert "count_up 2 fresh" "locals released on return (no stale state)"
if [[ "$scope_out" == *"STALE-STATE-BUG"* ]]; then
  echo "[scope] FAIL: local survived the return"; exit 1
fi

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
