"""#lib source includes for CUBE modules.

A module can pull in a shared library of CUBE functions with a comment
directive anywhere in its source (usually at the top):

    #lib http

Resolution order for <name> (with or without the .cube suffix):
  1. a path relative to the INCLUDING module's directory
     (only when it already ends with .cube - explicit relative include)
  2. <module dir>/libs/<name>.cube     (pack-local libs)
  3. <packs root>/libs/<name>.cube     (dir above the module's: shared libs
                                        across every pack of a module tree)
  4. <cuber repo>/modules/libs/<name>.cube  (libs shipped with cuber)

The lib source is inlined before everything else (native-FFI directives
included), so a lib may carry its own lib()/extern() declarations. Each
lib is inlined at most once per compilation (a second #lib is a no-op),
which also makes include cycles harmless.

Lib contract (V1 flat globals): a lib owns a namespace prefix for its
functions AND its globals (e.g. ht_* for http.cube); modules must not
reuse those names for their own state.
"""

from __future__ import annotations

import re
from pathlib import Path

_LIB_RE = re.compile(r"^\s*#lib\s+(\S+)\s*$")

REPO_ROOT = Path(__file__).resolve().parents[2]


class CubeLibError(Exception):
    pass


def _resolve(name: str, base: Path) -> Path:
    cand = base / name
    if name.endswith(".cube") and cand.is_file():
        return cand.resolve()
    fname = name if name.endswith(".cube") else name + ".cube"
    for d in (base, base.parent, REPO_ROOT / "modules"):
        c = d / "libs" / fname
        if c.is_file():
            return c.resolve()
    raise CubeLibError(
        f"#lib: cannot resolve {name!r} (looked in {base}, "
        f"{base.parent}/libs, {REPO_ROOT / 'modules' / 'libs'})")


def expand_libs(src: str, src_path: Path) -> str:
    """Inline every #lib directive of <src> (module at src_path)."""
    base = src_path.resolve().parent
    loaded: set = set()

    def expand(text: str) -> str:
        out: list = []
        for ln in text.splitlines():
            m = _LIB_RE.match(ln)
            if not m:
                out.append(ln)
                continue
            name = m.group(1)
            p = _resolve(name, base)
            if p in loaded:
                out.append(f"# (#lib {name}: already included)")
                continue
            loaded.add(p)
            out.append(f"# ---- begin #lib {name} ({p.name}) ----")
            out.append(expand(p.read_text(encoding="utf-8")))
            out.append(f"# ---- end #lib {name} ----")
        return "\n".join(out)

    return expand(src)
