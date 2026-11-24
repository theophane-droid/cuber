#!/usr/bin/env bash
# build.sh - THE simple cuber build surface. Exactly 4 profiles:
#
#   ./build.sh <linux|win> <debug|release> [embed=<payload.bc>]
#
#   linux : native toolchain, HTTP(S) via the SYSTEM libcurl (.so, dynamic)
#   win   : MinGW-w64 toolchain, HTTP(S) via native WinHTTP (winhttp.dll)
#   debug : -O0 -g, DEBUG define, debug API + shared lib for the Python debugger
#   release: size-optimized (-Os/-Oz + --gc-sections), the shipped profile
#   embed= : optional bytecode shipped INSIDE the binary (runs when no args)
#
# Output: build/<plat>-<type>/cuber[.exe]
set -euo pipefail
cd "$(dirname "$0")"

PLAT="${1:?usage: build.sh <linux|win> <debug|release> [embed=payload.bc]}"
TYPE="${2:?usage: build.sh <linux|win> <debug|release> [embed=payload.bc]}"
EMBED="${3:-}"

case "$PLAT:$TYPE" in
  linux:debug|linux:release|win:debug|win:release) ;;
  *) echo "usage: build.sh <linux|win> <debug|release> [embed=payload.bc]" >&2; exit 2 ;;
esac

case "$TYPE" in
  debug)   CTYPE=Debug ;;
  release) CTYPE=Release ;;
  *) echo "usage: build.sh <linux|win> <debug|release> [embed=payload.bc]" >&2; exit 2 ;;
esac

B="build/${PLAT}-${TYPE}"
ARGS=(-S . -B "$B" -DCMAKE_BUILD_TYPE="$CTYPE")
TOOLCHAIN=()
CURL_ARGS=()

if [ "$PLAT" = win ]; then
  TOOLCHAIN=(-DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake)
  CURL_ARGS=(-DBCVM_ENABLE_CURL=OFF)   # native WinHTTP, no third-party import
else
  CURL_ARGS=(-DBCVM_ENABLE_CURL=ON)    # system libcurl, dynamic link
fi

EMBED_ARGS=()
if [ -n "$EMBED" ]; then
  case "$EMBED" in
    embed=*) BC="${EMBED#embed=}"; [ -f "$BC" ] || { echo "embed: '$BC' not found" >&2; exit 2; }
             EMBED_ARGS=(-DBCVM_EMBED_PAYLOAD=ON "-DBCVM_EMBED_PAYLOAD_PATH=$BC") ;;
    *) echo "usage: build.sh <linux|win> <debug|release> [embed=payload.bc]" >&2; exit 2 ;;
  esac
fi

env -u LD_LIBRARY_PATH cmake "${ARGS[@]}" "${TOOLCHAIN[@]}" "${CURL_ARGS[@]}" "${EMBED_ARGS[@]}" \
  > /dev/null
env -u LD_LIBRARY_PATH cmake --build "$B" -j8 > /dev/null

BIN="$B/cuber"; [ "$PLAT" = win ] && BIN="$B/cuber.exe"
# release = smallest binary: strip explicitly (toolchain flag coverage varies)
if [ "$TYPE" = release ]; then
  if [ "$PLAT" = linux ]; then strip -s "$BIN"; strip -s "$B/libcuber.so" 2>/dev/null || true;
  else x86_64-w64-mingw32-strip -s "$BIN" 2>/dev/null || true;
       x86_64-w64-mingw32-strip -s "$B/cuber.dll" 2>/dev/null || true; fi
fi
echo "== $PLAT-$TYPE${EMBED:+ (embedded: ${EMBED#embed=})} =="
ls -la "$BIN"
if [ "$PLAT" = linux ]; then ldd "$BIN" | grep -Ei "curl|ssl|crypto" || echo "   (no curl/ssl deps shown)";
else true; fi
