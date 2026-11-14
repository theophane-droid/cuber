#!/bin/sh
# File-size policy: every code file stays under MAX_LINES lines.
#
# Rationale: this codebase is meant to be audited as a whole (small, secure
# by review). One-file-per-domain with a hard size cap keeps every module
# readable in one sitting and forces a split before a file becomes a dump.
#
# Applies to tracked and new (untracked but not ignored) files:
#   .c .h .py .sh .cube .md is NOT code; demos/captures may embed long
#   transcripts, so only code extensions are checked.
#
# Usage: bash tools/check_file_sizes.sh [max_lines]
# Exit code 0 = policy respected.

MAX=${1:-900}
cd "$(dirname "$0")/.." || exit 1

fail=0
git ls-files --cached --others --exclude-standard 2>/dev/null \
  | grep -E '\.(c|h|py|sh|cube)$' \
  | while read -r f; do
      n=$(wc -l < "$f" 2>/dev/null) || continue
      if [ "$n" -gt "$MAX" ]; then
        printf '[size] %6d > %d  %s\n' "$n" "$MAX" "$f"
      fi
    done > /tmp/check_file_sizes.$$

if [ -s /tmp/check_file_sizes.$$ ]; then
  echo "[size] FAIL: files above the ${MAX}-line cap (split by domain instead)"
  cat /tmp/check_file_sizes.$$
  rm -f /tmp/check_file_sizes.$$
  exit 1
fi
rm -f /tmp/check_file_sizes.$$
echo "[size] OK: all code files <= ${MAX} lines"
exit 0
