#!/usr/bin/env python3
"""Rewrite one config.set("C2", "<KEY>", ...) default in an agent source.

Single source of truth for the bake rule, used by:
- tools/embed_build.sh (CLI): bake a C2 profile into a payload at build time
- server/cube_commands.py `bake` (import): bake the profile into candidate
  agent sources at console-time

Values that look like integers are stored unquoted (the agent does
arithmetic on POLL/JITR); string keys keep their quotes.

CLI usage: bake_c2.py <source.cube> <KEY> <VALUE>
"""
import re
import sys
from pathlib import Path

# Only POLL/JITR are numeric in the config store; PORT (and every other
# key) must stay a string even when it looks like a number.
_NUMERIC_KEYS = ("POLL", "JITR")


def bake_key(src: str, key: str, val: str, first_only: bool = False) -> str:
    """One config.set("C2", "<KEY>", <default>) rewrite.

    The default literal is replaced by the baked value. first_only=True
    rewrites only the FIRST match: the agent source also assigns the same
    keys from runtime args further down (config.set("C2", "HOST",
    args.get(0))), and those must stay intact (server-side bake).
    first_only=False (the embed_build.sh flow) requires exactly one match:
    anything else is a source-layout problem to report, not to repair.

    Raises ValueError with the full context on any mismatch.
    """
    pat = re.compile(
        r'(config\.set\(\s*"C2"\s*,\s*"' + re.escape(key) + r'"\s*,)\s*[^)\n]*\)')
    numeric = key in _NUMERIC_KEYS and val.lstrip("-").isdigit()
    lit = val if numeric else '"%s"' % val.replace('"', '\\"')

    hits = 0

    def repl(m: "re.Match[str]") -> str:
        nonlocal hits
        hits += 1
        if hits > 1:
            if first_only:
                return m.group(0)  # keep the runtime-args override as-is
            raise ValueError(
                "expected exactly one C2 key %r, found %d" % (key, hits))
        return m.group(1) + " " + lit + ")"

    new = pat.sub(repl, src)
    if hits < 1:
        raise ValueError("no C2 key %r found in the agent source" % key)
    return new


def main() -> int:
    if len(sys.argv) != 4:
        sys.stderr.write(__doc__ + "\n")
        return 2
    path, key, val = sys.argv[1], sys.argv[2], sys.argv[3]
    src = Path(path).read_text(encoding="utf-8")
    try:
        new = bake_key(src, key, val)
    except ValueError as e:
        sys.stderr.write(f"bake_c2: {e}\n")
        return 1
    Path(path).write_text(new, encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
