"""#import source includes for CUBE modules (python-style namespaces).

A module pulls in a shared library of CUBE functions with a comment
directive, usually at the top of the file:

    #import http
    #import argv
    #import ij = inject        # explicit namespace alias

Resolution order for <name> (with or without the .cube suffix):
  1. a path relative to the IMPORTING module's directory (only when it
     already ends with .cube - explicit relative include)
  2. <module dir>/libs/<name>.cube and its OS subdirs common/ win/ lin/
  3. <packs root>/libs/<name>.cube and its OS subdirs (dir above the
     module: shared across every pack of a module tree)
  4. <cuber repo>/modules/libs/<name>.cube and its OS subdirs

Namespaces (the python-like part): every name DEFINED by the lib (its
top-level functions and its module-level assignments) is prefixed with
the lib's namespace at inline time, so the lib source is written plain:

    # inject.cube (namespace ij by default, or the alias given)
    def spawn(cmdline, buf, off, len): ...
    raddr = 0

becomes, once inlined:

    def ij_spawn(cmdline, buf, off, len): ...
    ij_raddr = 0

and the module calls it exactly like a python module: `ij.spawn(...)`,
reads `ij.raddr`, and assigns into lib globals with `job.usage = "..."`
(the compiler desugars dotted names to the prefixed flat names).

Lib internals (function-LOCAL variables - flat globals in V1) are NOT
prefixed: they must stay unique by convention (write them with a
per-function prefix).

The lib source is inlined before everything else (native-FFI directives
included), so a lib may carry its own lib()/extern() declarations and its
own #import includes. Each lib is inlined at most once per compilation
per namespace - a second import of the same name is a no-op, which also
makes include cycles harmless.
"""

from __future__ import annotations

import ast
import re
from pathlib import Path
from typing import Dict, Optional, Set

_RE_LIB = re.compile(r"^\s*#(?:import|lib)\s+(\S+)(?:\s+as\s+(\S+))?\s*$")

REPO_ROOT = Path(__file__).resolve().parents[2]


class CubeLibError(Exception):
    pass


def _os_subdirs(base: Path):
    """Ordered libs/ subdirs for a base dir: the OS twin matching the
    importing module's own directory wins, common/ always available.

    A module in a win/ dir resolves `reg` to libs/win/reg.cube; a module
    in a lin/ dir gets the lin/ twin; anything else (pack root, all/)
    only resolves common libs - an OS twin would be a lie for a
    multi-platform module."""
    name = base.name.lower()
    if name == "lin":
        return ("lin/", "common/", "")
    if name == "win":
        return ("win/", "common/", "")
    return ("common/", "")


def _resolve(name: str, base: Path) -> Path:
    if name.endswith(".cube"):
        cand = base / name
        if cand.is_file():
            return cand.resolve()
    fname = name if name.endswith(".cube") else name + ".cube"
    # module dir, parent (pack), grand-parent (the packs root), the
    # great-grand-parent (the PLUGIN root - layout <plugin>/modules/
    # <pack>/[win|lin|all]/ with <plugin>/lib/), then cuber's own modules
    roots = [base, base.parent, base.parent.parent,
             base.parent.parent.parent, REPO_ROOT / "modules"]
    subs = _os_subdirs(base)
    seen: set = set()
    for root in roots:
        if root in seen:
            continue
        seen.add(root)
        for sub in subs:
            for libdir in ("lib", "libs"):   # plugin layout + legacy name
                c = root / libdir / sub / fname
                if c.is_file():
                    return c.resolve()
    raise CubeLibError(
        f"#import: cannot resolve {name!r} (looked under {base}, {base.parent}, "
        f"{base.parent.parent}, {base.parent.parent.parent}, "
        f"{REPO_ROOT / 'modules'} in lib[s]{{,/{'/'.join(s.rstrip('/') for s in subs)}}})")


def _owned_names(src: str) -> Set[str]:
    """Top-level names a lib defines: functions + module-level assignments."""
    tree = ast.parse(src)
    owned: Set[str] = set()
    for node in tree.body:
        if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
            owned.add(node.name)
        elif isinstance(node, ast.Assign):
            for t in node.targets:
                if isinstance(t, ast.Name):
                    owned.add(t.id)
                elif isinstance(t, ast.Attribute):
                    owned.add(f"{t.value.id}_{t.attr}")
    return owned


class _Prefixer(ast.NodeTransformer):
    """Rename every reference to an owned name to <ns>_<name>."""

    def __init__(self, ns: str, owned: Set[str]):
        self.ns = ns
        self.owned = owned

    def _prefixed(self, name: str) -> Optional[str]:
        if name in self.owned:
            return f"{self.ns}_{name}"
        return None

    def visit_Name(self, node: ast.Name):  # noqa: N802
        new = self._prefixed(node.id)
        if new:
            return ast.copy_location(ast.Name(id=new, ctx=node.ctx), node)
        return node

    def visit_FunctionDef(self, node: ast.FunctionDef):  # noqa: N802
        new = self._prefixed(node.name)
        if new:
            node.name = new
        self.generic_visit(node)
        return node


def _namespace(ns: str, src: str) -> str:
    """Prefix a lib's owned names with its namespace (ast round-trip)."""
    tree = ast.parse(src)
    tree = _Prefixer(ns, _owned_names(src)).visit(tree)
    ast.fix_missing_locations(tree)
    return ast.unparse(tree)


def expand_libs(src: str, src_path: Path) -> str:
    """Inline every #import directive of <src> (module at src_path)."""
    base = src_path.resolve().parent
    loaded: Dict[str, Path] = {}

    def import_one(name: str, ns: str) -> str:
        p = _resolve(name, base)
        key = f"{ns}={p}"
        if key in loaded:
            return f"# (#import {name} as {ns}: already included)"
        loaded[key] = p
        text = p.read_text(encoding="utf-8")
        # 1. recursively process the lib's own #import lines (they are
        #    comments: collect them before the ast round-trip drops them)
        inner = []
        kept = []
        for ln in text.splitlines():
            m = _RE_LIB.match(ln)
            if m:
                inner.append((m.group(1), m.group(2) or m.group(1).split("/")[-1].replace(".cube", "")))
            else:
                kept.append(ln)
        body = "\n".join(kept)
        # 2. namespace the lib's own names
        body = _namespace(ns, body)
        # 3. expand the lib's own imports under this lib's directory
        for iname, ins in inner:
            body = body + "\n" + import_one_rel(iname, ins, p.parent)
        return f"# ---- begin #import {name} (as {ns}) ----\n{body}\n# ---- end #import {name} ----"

    def import_one_rel(name: str, ns: str, rel_base: Path) -> str:
        # inner imports of a lib resolve relative to THAT lib first,
        # then the original module base
        nonlocal base
        save = base
        base = rel_base
        try:
            return import_one(name, ns)
        finally:
            base = save

    out: list = []
    for ln in src.splitlines():
        m = _RE_LIB.match(ln)
        if not m:
            out.append(ln)
            continue
        name = m.group(1)
        ns = m.group(2) or name.split("/")[-1].replace(".cube", "")
        out.append(import_one(name, ns))
    return "\n".join(out)
