#!/usr/bin/env python3
"""Parse include/bcvm_ref.h to obtain opcode and hostcall mappings.

This is the single source of truth for all Python tools.
"""

from __future__ import annotations

import os
import re
import sys
from dataclasses import dataclass
from typing import Dict, Tuple


@dataclass(frozen=True)
class RefTables:
    op_name_to_code: Dict[str, int]
    op_code_to_name: Dict[int, str]
    op_imm_bytes: Dict[int, int]
    host_name_to_id: Dict[str, int]
    host_id_to_name: Dict[int, str]


_OP_RE = re.compile(r"^\s*X\((?P<name>[A-Z0-9_]+)\s*,\s*(?P<val>0x[0-9A-Fa-f]+|\d+)\s*,\s*(?P<imm>\d+)\s*\)\s*\\?\s*$")
_HOST_RE = re.compile(r"^\s*X\((?P<sym>HOST_[A-Z0-9_]+)\s*,\s*(?P<val>0x[0-9A-Fa-f]+|\d+)\s*\)\s*\\?\s*$")


def _to_int(s: str) -> int:
    s = s.strip()
    return int(s, 0)


def load_ref(repo_root: str | None = None) -> RefTables:
    # Frozen (PyInstaller) builds cannot resolve the repo tree from __file__:
    # fall back to the bundled copy in the extraction dir (sys._MEIPASS).
    meipass = getattr(sys, "_MEIPASS", None)
    if (repo_root is None or
            not os.path.isfile(os.path.join(repo_root, "include", "bcvm_ref.h"))):
        if meipass and os.path.isfile(os.path.join(meipass, "include", "bcvm_ref.h")):
            repo_root = meipass
    if repo_root is None:
        repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    path = os.path.join(repo_root, "include", "bcvm_ref.h")
    with open(path, "r", encoding="utf-8") as f:
        lines = f.readlines()

    op_name_to_code: Dict[str, int] = {}
    op_code_to_name: Dict[int, str] = {}
    op_imm_bytes: Dict[int, int] = {}
    host_name_to_id: Dict[str, int] = {}
    host_id_to_name: Dict[int, str] = {}

    in_op = False
    in_host = False
    for line in lines:
        if "#define BCVM_OPCODE_LIST" in line:
            in_op = True
            in_host = False
            continue
        if "#define BCVM_HOSTCALL_LIST" in line:
            in_host = True
            in_op = False
            continue

        if in_op:
            m = _OP_RE.match(line)
            if m:
                name = m.group("name")
                val = _to_int(m.group("val"))
                imm = int(m.group("imm"))
                op_name_to_code[name] = val
                op_code_to_name[val] = name
                op_imm_bytes[val] = imm
            # stop when list ends
            if line.strip().endswith(")") is False and line.strip().endswith("\\") is False and "X(" not in line:
                # tolerate
                pass
        if in_host:
            m = _HOST_RE.match(line)
            if m:
                sym = m.group("sym")
                val = _to_int(m.group("val"))
                host_name_to_id[sym.replace("HOST_", "")] = val
                host_id_to_name[val] = sym.replace("HOST_", "")

    if not op_name_to_code or not host_id_to_name:
        raise RuntimeError(f"Failed to parse reference tables from {path}")

    return RefTables(
        op_name_to_code=op_name_to_code,
        op_code_to_name=op_code_to_name,
        op_imm_bytes=op_imm_bytes,
        host_name_to_id=host_name_to_id,
        host_id_to_name=host_id_to_name,
    )


if __name__ == "__main__":
    r = load_ref()
    print(f"Loaded {len(r.op_name_to_code)} opcodes and {len(r.host_id_to_name)} hostcalls")
