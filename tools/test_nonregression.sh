#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

say(){ echo "[nr] $*"; }

say "file size policy (max 900 lines per code file)"
bash tools/check_file_sizes.sh

say "compile cube examples"
for f in examples/*.cube; do
  python3 tools/cube_lang.py "$f" -o "${f%.cube}.bc" >/dev/null
done

say "build Debug (build/)"
rm -rf build
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBCVM_ENABLE_DEBUG_API=ON >/dev/null
cmake --build build -j 2 >/dev/null

say "run cube example suite (Debug)"
./tools/test_cube_examples.sh >/dev/null

say "fs jail boundary + re_replace empty-pattern regressions"
if [[ "$(uname -s | tr '[:upper:]' '[:lower:]')" == linux* ]]; then
  jt="$(mktemp -d)"
  mkdir -p "$jt/jail" "$jt/jailsibling"
  echo INSIDE > "$jt/jail/ok.txt"
  echo ESCAPED > "$jt/jailsibling/evil.txt"
  cat > "$jt/read.cube" <<'CAKE'
def main():
    b = fs.read(args.get(0))
    print(enc.utf8_to_str(b))
    return 0
CAKE
  python3 tools/cube_lang.py "$jt/read.cube" -o "$jt/read.bc" >/dev/null
  # same-prefix sibling directory (jail vs jailsibling) must be DENIED
  if env -u LD_LIBRARY_PATH BCVM_FS_ROOT="$jt/jail" ./build/cuber \
       "$jt/read.bc" "$jt/jailsibling/evil.txt" >"$jt/evil.out" 2>&1; then
    echo "[jail] FAIL: sibling-prefix path escaped the fs root"
    exit 1
  fi
  if ! grep -q "outside FS_ROOT" "$jt/evil.out"; then
    echo "[jail] FAIL: sibling-prefix path failed for another reason:"; cat "$jt/evil.out"
    exit 1
  fi
  # inside the jail still works
  out=$(env -u LD_LIBRARY_PATH BCVM_FS_ROOT="$jt/jail" ./build/cuber \
        "$jt/read.bc" "$jt/jail/ok.txt")
  if [[ "$out" != *INSIDE* ]]; then
    echo "[jail] FAIL: in-jail read broken: $out"
    exit 1
  fi
  # RE_REPLACE with an empty pattern must terminate (used to loop forever)
  cat > "$jt/recase.bcasm" <<'ASM'
; empty-pattern RE_REPLACE must terminate, not hang
PUSHS ""
PUSHS "hello"
PUSHS "X"
HOST RE_REPLACE 3
HOST PRINT 1
HALT
ASM
  python3 tools/bcasm.py "$jt/recase.bcasm" -o "$jt/recase.bc" >/dev/null
  out=$(timeout 5 ./build/cuber "$jt/recase.bc")
  if [[ "$out" != "XhXeXlXlXoX" ]]; then
    echo "[re] FAIL: empty-pattern RE_REPLACE output: $out"
    exit 1
  fi
  echo "[jail] OK: sibling prefix denied, in-jail read ok"
  echo "[re] OK: empty-pattern RE_REPLACE terminates"
  rm -rf "$jt"
fi

say "run nativeffi pack suite (Debug)"
bash ./tools/test_nativeffi_pack.sh >/dev/null

say "run debugger smoke"
bash ./tools/test_bcdbg_rt_smoke.sh >/dev/null

say "build Release (build_rel/)"
rm -rf build_rel
CURL_A=""
if command -v pkg-config >/dev/null 2>&1; then
  CURL_A="$(pkg-config --variable=libdir libcurl 2>/dev/null)/libcurl.a"
fi
if [[ -n "$CURL_A" && -f "$CURL_A" ]]; then
  # static curl is available: enforce it in Release and verify no dynamic link
  cmake -S . -B build_rel -DCMAKE_BUILD_TYPE=Release -DBCVM_ENABLE_CURL=ON >/dev/null
  cmake --build build_rel -j 1 >/dev/null
else
  say "libcurl.a not available - building Release without HTTP hostcalls"
  cmake -S . -B build_rel -DCMAKE_BUILD_TYPE=Release -DBCVM_ENABLE_CURL=OFF >/dev/null
  cmake --build build_rel -j 1 >/dev/null
fi

say "verify no dynamic libcurl in Release (static-curl builds only)"
if [[ -n "$CURL_A" && -f "$CURL_A" ]]; then
  if ldd build_rel/cuber | grep -i curl >/dev/null 2>&1; then
    echo "[nr] FAIL: build_rel/cuber links dynamic libcurl" >&2
    ldd build_rel/cuber | grep -i curl >&2
    exit 1
  fi
fi

say "verify bcvm_shared not built in Release"
if ls build_rel | grep -q bcvm_shared; then
  echo "[nr] FAIL: bcvm_shared present in Release build" >&2
  ls -lah build_rel >&2
  exit 1
fi

say "run key examples under Release"
./build_rel/cuber examples/lang_v1_hello.bc >/dev/null
./build_rel/cuber examples/lang_v1_mem_bytes_smoke.bc >/dev/null
./build_rel/cuber examples/lang_v1_structs_smoke.bc >/dev/null
./build_rel/cuber examples/lang_v1_endian_be.bc >/dev/null
./build_rel/cuber examples/lang_v1_dyn_import_file.bc >/dev/null
./build_rel/cuber examples/lang_v1_ckpt_rollback.bc >/dev/null
BCVM_ALLOW_FFI=1 ./build_rel/cuber examples/lang_v1_linux_getcwd.bc >/dev/null

say "run nativeffi pack suite (Release)"
if [[ "$(uname -s | tr '[:upper:]' '[:lower:]')" == linux* ]]; then
  ./build_rel/cuber examples/nativeffi_pack/linux_getcwd_auto.bc >/dev/null
  ./build_rel/cuber examples/nativeffi_pack/linux_readlink_self_exe.bc >/dev/null
  ./build_rel/cuber examples/nativeffi_pack/pointers_demo.bc >/dev/null
fi

# Memory-seal audit: sealed pool strings and the bytecode itself must not
# appear in plaintext in an idle beacon's memory image.
say "run memory seal audit (Release)"
if [[ "$(uname -s | tr '[:upper:]' '[:lower:]')" == linux* ]]; then
  python3 tools/check_mem_seal.py
fi

# Size exigence: the minimal operator build stays under 100 KB - measured on
# the SMALLEST flavor available (clang+LTO+ICF when clang is installed,
# otherwise the default gcc build).
if [[ "$(uname -s | tr '[:upper:]' '[:lower:]')" == linux* ]]; then
  say "small profile build (SIZEOPT): size exigence < 100 KB"
  rm -rf build_small
  if command -v clang >/dev/null 2>&1; then
    CC=clang cmake -S . -B build_small -DCMAKE_BUILD_TYPE=Release \
        -DBCVM_SIZEOPT=ON -DBCVM_ENABLE_CURL=OFF -DBCVM_ENABLE_PROCESS=OFF \
        -DBCVM_ENABLE_DEBUG_API=OFF >/dev/null
  else
    cmake -S . -B build_small -DCMAKE_BUILD_TYPE=Release \
        -DBCVM_SIZEOPT=ON -DBCVM_ENABLE_CURL=OFF -DBCVM_ENABLE_PROCESS=OFF \
        -DBCVM_ENABLE_DEBUG_API=OFF >/dev/null
  fi
  cmake --build build_small -j 2 >/dev/null 2>&1
  sz=$(stat -c %s build_small/cuber)
  if (( sz >= 102400 )); then
    echo "[size] FAIL: build_small/cuber is ${sz} bytes (exigence: < 102400)"
    exit 1
  fi
  echo "[size] OK: build_small/cuber is ${sz} bytes (< 100 KB)"
fi

# Portability exigence: a runner flavor with NO shared-library dependency,
# so it executes on a destination that lacks the build host's libs
# (older glibc, no libcurl, no loader quirks). glibc -static here;
# tools/build_portable.sh additionally builds the 186 KB musl flavor.
if [[ "$(uname -s | tr '[:upper:]' '[:lower:]')" == linux* ]]; then
  say "portable build: fully static runner (no shared libs)"
  rm -rf build_static
  cmake -S . -B build_static -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_EXE_LINKER_FLAGS=-static >/dev/null
  cmake --build build_static -j 2 >/dev/null 2>&1
  ldd_out=$(ldd build_static/cuber 2>&1 || true)
  if ! grep -qE "statically linked|not a dynamic executable" <<<"$ldd_out"; then
    echo "[portable] FAIL: static runner still has shared deps:"; echo "$ldd_out"
    exit 1
  fi
  ./build_static/cuber examples/arith.bc >/dev/null
  echo "[portable] OK: build_static/cuber runs bytecode, zero shared libs"
fi

# Server feature battery (needs a working python3 and the sqlite3 module):
# dynamic listeners, state db persistence/restore, client bake, completion.
if [[ "$(uname -s | tr '[:upper:]' '[:lower:]')" == linux* ]] \
   && python3 -c "import sqlite3" >/dev/null 2>&1; then
  say "server feature suite (listeners/sqlite/bake)"
  python3 tools/test_server_features.py --cuber ./build/cuber
fi

# YARA corpus audit (opt-in): runs only when the yara binary is installed
# and the open-source corpora are already cloned (see tools/yara_audit.sh).
# Prints the rules that match so a new visible fingerprint is caught in
# review; known categories (compiler cosmetics, capability traits, utility
# regex false positives) are documented in the audit script header.
if command -v yara >/dev/null 2>&1 && [[ -d "${YARA_AUDIT_CORPUS:-/tmp/yara-audit}/elastic" ]]; then
  say "yara corpus audit (print-only)"
  bash tools/yara_audit.sh >/dev/null
fi

say "OK"
