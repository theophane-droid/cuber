"""Module metadata: the `# META` comment block parsed from CUBE sources.

A module documents itself with leading comment lines:

    # META name: scm_exec
    # META desc: psexec-like SCM service creation lateral movement
    # META platform: windows          # any | windows | linux
    # META pack: lat                  # pack grouping for pack calls
    # META arg: host "target host, or 'local' to test on the pivot SCM"
    # META arg: user required "DOMAIN\\user with admin rights on the target"
    # META arg: pass required secret "account password"
    # META arg: cleanup "remove service + payload when done" default=no choices=yes,no

Rules
-----
- Only `# META key: value` comment lines are considered; any other comment
  is ignored, and META lines may appear anywhere (usually at the top).
- Keys: `name` (optional, defaults to the file stem), `desc`,
  `platform`, `pack`, and repeated `arg` lines.
- Arg flags (space-separated before the description):
  `required`, `secret`, `default=<value>`, `choices=<a,b,...>`.
- The platform guard is enforced by the console at dispatch time
  (module platform vs agent platform).

The parser is pure: no VM, no compile. It is used by tools/cube_lang.py
(--meta prints the help of a source) and by the management console
(help <module>, pack resolution, platform checks).
"""

from __future__ import annotations

import re
from typing import List, Optional

_META_RE = re.compile(r"^\s*#\s*META\s+([a-zA-Z_]+)\s*:\s*(.*)$")

VALID_PLATFORMS = ("any", "windows", "linux")


class MetaError(Exception):
    pass


def parse_module_meta(source: str) -> Optional[dict]:
    """Parse the `# META` lines of a .cube source.

    Returns None when the source has no META lines at all, a validated
    dict otherwise, raises MetaError on malformed lines.
    """
    got_any = False
    meta: dict = {"args": []}
    for raw in source.splitlines():
        m = _META_RE.match(raw)
        if not m:
            continue
        got_any = True
        key = m.group(1).lower()
        val = m.group(2).strip()
        if key == "arg":
            meta["args"].append(_parse_arg(val))
        elif key in ("name", "desc", "platform", "pack"):
            if key in meta:
                raise MetaError(f"duplicate META key '{key}'")
            meta[key] = val
            if key == "platform" and val not in VALID_PLATFORMS:
                raise MetaError(
                    f"META platform must be one of {VALID_PLATFORMS}, got '{val}'")
            if key == "pack" and not re.match(r"^[a-z0-9_]+$", val or ""):
                raise MetaError(
                    f"META pack must be a lowercase slug, got '{val}'")
        else:
            raise MetaError(f"unknown META key '{key}'")
    if not got_any:
        return None
    meta.setdefault("platform", "any")
    return meta


def _parse_arg(val: str) -> dict:
    """Parse `<name> [flags...] "description"` after `META arg:`."""
    m = re.match(r'^([a-zA-Z_][a-zA-Z0-9_]*)\s*(.*)$', val)
    if not m:
        raise MetaError(f"bad META arg line: {val!r}")
    name, rest = m.group(1), m.group(2).strip()
    arg: dict = {"name": name, "desc": "", "required": False,
                 "secret": False, "default": None, "choices": None}
    # the description is the (single) quoted segment; flags are whatever
    # remains, on either side of it
    desc_m = re.search(r'"([^"]*)"', rest)
    if desc_m:
        arg["desc"] = desc_m.group(1)
        rest = (rest[:desc_m.start()] + " " + rest[desc_m.end():]).strip()
    for tok in rest.split():
        if tok == "required":
            arg["required"] = True
        elif tok == "secret":
            arg["secret"] = True
        elif tok.startswith("default="):
            arg["default"] = tok[len("default="):]
        elif tok.startswith("choices="):
            arg["choices"] = tok[len("choices="):].split(",")
        else:
            raise MetaError(f"unknown arg flag '{tok}' (arg '{name}')")
    return arg


def usage_line(meta: dict, name: str) -> str:
    parts = [a["name"] for a in meta.get("args", [])]
    opt = [p for p, a in zip(parts, meta.get("args", []))
           if not a["required"]]
    s = name
    if parts:
        s += " " + " ".join(
            f"<{p}>" if a["required"] else f"[{p}={a['default'] or '...'}]"
            for p, a in zip(parts, meta.get("args", [])))
    return s


def render_help(meta: dict, name: str) -> str:
    out = [f"{usage_line(meta, name)}"]
    if meta.get("desc"):
        out.append(f"  {meta['desc']}")
    out.append(f"  platform: {meta.get('platform', 'any')}"
               + (f"   pack: {meta['pack']}" if meta.get("pack") else ""))
    for a in meta.get("args", []):
        flags: List[str] = []
        if a["required"]:
            flags.append("required")
        if a["secret"]:
            flags.append("secret")
        if a["default"] is not None:
            flags.append(f"default={a['default']}")
        if a["choices"]:
            flags.append("choices=" + "|".join(a["choices"]))
        line = f"  {a['name']:12s}"
        if flags:
            line += f" [{', '.join(flags)}]"
        line += f"  {a['desc']}"
        out.append(line)
    return "\n".join(out)
