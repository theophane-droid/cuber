#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}" )/.." && pwd)"
cd "$ROOT"

say(){ echo "[nativeffi] $*"; }

say "compile examples/nativeffi_pack/*.tlg"
for f in examples/nativeffi_pack/*.tlg; do
  out="${f%.tlg}.bc"
  python3 tools/taramis_lang.py "$f" -o "$out" >/dev/null
done
say "compile OK"

if [[ "$(uname -s | tr '[:upper:]' '[:lower:]')" == linux* ]]; then
  say "run linux_getcwd_auto (FFI enabled via config)"
  ./build/mbc examples/nativeffi_pack/linux_getcwd_auto.bc >/dev/null

  say "run linux_readlink_self_exe"
  ./build/mbc examples/nativeffi_pack/linux_readlink_self_exe.bc >/dev/null

  say "run pointers_demo"
  ./build/mbc examples/nativeffi_pack/pointers_demo.bc >/dev/null

  say "run linux_ffi_fault_guard (faulting native call must not crash the VM)"
  ./build/mbc examples/nativeffi_pack/linux_ffi_fault_guard.bc >/dev/null
fi

say "done"
