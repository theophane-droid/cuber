#!/usr/bin/env bash
# build_release.sh - build the standalone release artifacts into dist/.
#
# Artifacts:
#   mbc-linux-x64-curl        cuber, Release, system libcurl (HTTP hostcalls)
#   mbc-linux-x64-nocurl      cuber, Release, no HTTP hostcalls
#   mbc-windows-x64.exe       cuber, Release, native WinHTTP (HTTP hostcalls)
#   mbc-server-linux-x64      management server (PyInstaller onefile)
#   mbc-client-linux-x64      operator client (PyInstaller onefile)
#   SHA256SUMS
#
# Windows+curl is not shipped: the maintained cross-build has no matching
# curl SDK, and the native WinHTTP backend provides HTTP(S) without any
# third-party import (see docs/build_and_linking.md).
#
# Usage: tools/build_release.sh [version]
set -euo pipefail
cd "$(dirname "$0")/.."

VERSION="${1:-$(git describe --tags --always 2>/dev/null || echo dev)}"
DIST="dist"

say(){ echo "[release] $*"; }

command -v cmake >/dev/null || { echo "cmake missing" >&2; exit 1; }
command -v x86_64-w64-mingw32-gcc >/dev/null || { echo "gcc-mingw-w64 missing (apt install gcc-mingw-w64)" >&2; exit 1; }

rm -rf "$DIST"; mkdir -p "$DIST"

# ---- 1. mbc linux (curl) - the documented release profile
say "build linux release (curl)"
./build.sh linux release
cp build/linux-release/cuber "$DIST/mbc-linux-x64-curl"

# ---- 2. mbc linux (no curl) - same profile, HTTP hostcalls off
say "build linux release (no curl)"
B=build/linux-release-nocurl
env -u LD_LIBRARY_PATH cmake -S . -B "$B" -DCMAKE_BUILD_TYPE=Release \
    -DBCVM_ENABLE_CURL=OFF >/dev/null
env -u LD_LIBRARY_PATH cmake --build "$B" -j >/dev/null
strip -s "$B/cuber"
cp "$B/cuber" "$DIST/mbc-linux-x64-nocurl"

# ---- 3. mbc windows (WinHTTP)
say "build windows release (WinHTTP)"
./build.sh win release
cp build/win-release/cuber.exe "$DIST/mbc-windows-x64.exe"

# ---- 4/5. server + client standalone (PyInstaller onefile)
VENV=build/release-venv
if [ ! -x "$VENV/bin/pyinstaller" ]; then
    say "prepare PyInstaller venv ($VENV)"
    python3 -m venv "$VENV"
    "$VENV/bin/pip" install --quiet pyinstaller >/dev/null
fi
PYS="$VENV/bin/pyinstaller"

say "build mbc-server-linux-x64"
"$PYS" --onefile --clean --strip \
    --name mbc-server-linux-x64 --distpath "$DIST" --workpath build/pyi-server \
    --paths tools --paths server \
    --hidden-import cube_lang --hidden-import bcasm --hidden-import refparse \
    --collect-submodules cubelib \
    --add-data "include/bcvm_ref.h:include" \
    --add-data "agents/builtins:agents/builtins" \
    --add-data "agents/cube_agent.cube:agents" \
    --add-data "wrappers:wrappers" \
    server/cube_server.py

say "build mbc-client-linux-x64"
"$PYS" --onefile --clean --strip \
    --name mbc-client-linux-x64 --distpath "$DIST" --workpath build/pyi-client \
    server/cube_client.py

# ---- 6. checksums
say "checksums"
( cd "$DIST" && sha256sum * > SHA256SUMS )

say "artifacts for $VERSION:"
ls -la "$DIST"
