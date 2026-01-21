#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="$ROOT_DIR/docs"
DST="$ROOT_DIR/site/content/docs"

mkdir -p "$DST"

# Generate Hugo pages from docs/*.md.
# We add front matter with a title (derived from the first H1 if present, else from filename)
# and remove the first H1 from the body to avoid duplicate titles.
rm -f "$DST"/*.md

for f in "$SRC"/*.md; do
  [ -e "$f" ] || continue
  base="$(basename "$f")"
  out="$DST/$base"

  # Extract first H1 title
  title="$(awk 'BEGIN{t=""} /^# /{sub(/^# /, ""); t=$0; print t; exit} {next} END{ }' "$f" | head -n1)"
  if [ -z "$title" ]; then
    title="${base%.md}"
  fi

  {
    echo "---"
    echo "title: \"$title\""
    echo "---"
    echo
    # Remove the first H1 line (only the first match)
    awk 'BEGIN{skipped=0} /^# /{ if (!skipped){skipped=1; next} } {print}' "$f"
  } > "$out"
done

# Ensure a Docs section index exists.
if [ ! -f "$DST/_index.md" ]; then
  cat > "$DST/_index.md" <<'MD'
---
title: "Docs"
---

Welcome to the BCVM documentation.

Use the left navigation (or the list below) to browse topics.
MD
fi

echo "Synced docs -> $DST"
