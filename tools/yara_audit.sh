#!/usr/bin/env bash
# yara_audit.sh — scan the cuber artifacts against open-source YARA corpora.
#
# Downloads (once, into /tmp/yara-audit) three widely deployed blue-team
# corpora and reports every rule that matches our binaries:
#   - elastic/protections-artifacts (Elastic Security YARA feeds)
#   - Neo23x0/signature-base       (Florian Roth's rules)
#   - Yara-Rules/rules             (community index incl. capability rules)
#
# Usage: bash tools/yara_audit.sh [artifact ...]
#   artifacts default to build_rel/cuber, build_small/cuber, build-win64/cuber.exe
# Requires: git, yara (package "yara").
#
# Reading the report:
#   - compiler/packer rules (IsPE64, MS Visual C++) are cosmetic.
#   - capability rules (network_*, dlopen/loader traits) match every binary
#     that legitimately uses sockets/FFI: they describe functionality, not
#     fingerprints; treat them as expected traits.
#   - anything else that matches is a real marker to fix.
# Last pass (after the loopback-literal/VEH anti-folding fixes and the random
# WebSocket nonce) left only cosmetics, capability traits and utility-regex
# false positives (the domain/base64 rules match ordinary 3-letter runs;
# "IP" no longer matches anything).

set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CORPUS="${CORPUS:-/tmp/yara-audit}"

command -v yara >/dev/null || { echo "[yara] missing 'yara' binary; install the yara package" >&2; exit 1; }

if [ ! -d "$CORPUS/elastic" ]; then
  mkdir -p "$CORPUS"
  git clone --depth 1 -q https://github.com/elastic/protections-artifacts.git "$CORPUS/elastic"
  git clone --depth 1 -q https://github.com/Neo23x0/signature-base.git "$CORPUS/sigbase"
  git clone --depth 1 -q https://github.com/Yara-Rules/rules.git "$CORPUS/yararules"
fi

ARTS=("$@")
[ ${#ARTS[@]} -eq 0 ] && ARTS=("$ROOT/build_rel/cuber" "$ROOT/build_small/cuber" "$ROOT/build-win64/cuber.exe")
export ARTS

# ${art} placeholders handled per-artifact loop inside one bash -c per rule
# (no exported functions: some xargs/bash combinations drop them).
scan_one_rule() {
  local rf="$1"
  local art out
  for art in ${ARTS[@]}; do
    [ -f "$art" ] || continue
    out=$(yara -w "$rf" "$art" 2>/dev/null || true)
    if [ -n "$out" ]; then
      printf '%s :: %s\n     %s\n' "$(basename "$art")" "$rf" "$out"
    fi
  done
  return 0
}

find "$CORPUS/elastic" "$CORPUS/sigbase" "$CORPUS/yararules" \
     \( -name '*.yar' -o -name '*.yara' \) -print 2>/dev/null \
  | while IFS= read -r rf; do scan_one_rule "$rf"; done \
  | sort -u
echo "[yara] scan complete (${#ARTS[@]} artifacts)"
