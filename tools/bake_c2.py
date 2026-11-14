#!/usr/bin/env python3
"""Rewrite one config.set("C2", "<KEY>", ...) default in an agent source.

Used by tools/embed_build.sh to bake a C2 profile into a payload at build
time. Values that look like integers are stored unquoted (the agent does
arithmetic on POLL/JITR); string keys keep their quotes.

Usage: bake_c2.py <source.cube> <KEY> <VALUE>
"""
import re
import sys
import tempfile
from pathlib import Path


def main() -> int:
    if len(sys.argv) != 4:
        sys.stderr.write(__doc__)
        return 2
    path, key, val = sys.argv[1], sys.argv[2], sys.argv[3]
    src = Path(path).read_text(encoding="utf-8")

    # match the whole call: the C2 key prefix, the old value (no closing
    # paren inside), up to and including the closing paren of config.set(...)
    pat = re.compile(
        r'(config\.set\(\s*"C2"\s*,\s*"' + re.escape(key) + r'"\s*,)\s*[^)\n]*\)'
    )
    # Only POLL/JITR are numeric in the config store; PORT (and every other
    # key) must stay a string even when it looks like a number.
    numeric = key in ("POLL", "JITR") and val.lstrip("-").isdigit()
    lit = val if numeric else '"%s"' % val.replace('"', '\\"')

    def repl(m: "re.Match[str]") -> str:
        return m.group(1) + " " + lit + ")"

    new, n = pat.subn(repl, src)
    if n != 1:
        sys.stderr.write("bake_c2: expected exactly one C2 key %r, found %d\n"
                         % (key, n))
        return 1

    # Normalizes: everything from the key marker to the end of the set(...)
    # call is replaced by the baked literal (drops old value + comments --
    # comments on the baked line are removed, the rest of the file is intact).
    Path(path).write_text(new, encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
