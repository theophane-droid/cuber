#!/usr/bin/env python3
"""Disassembler for BCVM .bc files.

Uses include/bcvm_ref.h as the single source of truth.
"""

from __future__ import annotations

import argparse
import os
import struct
from typing import List, Tuple

from refparse import load_ref


MAGIC = 0x4243564D  # 'BCVM'


def rd_u8(buf: bytes, off: int) -> Tuple[int, int]:
    return buf[off], off + 1


def rd_u16(buf: bytes, off: int) -> Tuple[int, int]:
    return struct.unpack_from('<H', buf, off)[0], off + 2


def rd_u32(buf: bytes, off: int) -> Tuple[int, int]:
    return struct.unpack_from('<I', buf, off)[0], off + 4


def rd_i64(buf: bytes, off: int) -> Tuple[int, int]:
    return struct.unpack_from('<q', buf, off)[0], off + 8


def rd_f64(buf: bytes, off: int) -> Tuple[float, int]:
    return struct.unpack_from('<d', buf, off)[0], off + 8


def rd_bytes(buf: bytes, off: int, n: int) -> Tuple[bytes, int]:
    return buf[off:off + n], off + n


def rd_str(buf: bytes, off: int) -> Tuple[str, int]:
    ln, off = rd_u32(buf, off)
    raw, off = rd_bytes(buf, off, ln)
    return raw.decode('utf-8', errors='replace'), off


def load_bc(path: str):
    data = open(path, 'rb').read()
    off = 0
    magic, off = rd_u32(data, off)
    if magic != MAGIC:
        raise SystemExit(f"Bad magic (expected BCVM): 0x{magic:08x}")
    ver, off = rd_u8(data, off)
    flags, off = rd_u8(data, off)
    n_ints, off = rd_u16(data, off)
    n_floats, off = rd_u16(data, off)
    n_strings, off = rd_u16(data, off)
    n_globals, off = rd_u16(data, off)
    code_size, off = rd_u32(data, off)

    ints: List[int] = []
    floats: List[float] = []
    strings: List[str] = []
    for _ in range(n_ints):
        v, off = rd_i64(data, off)
        ints.append(v)
    for _ in range(n_floats):
        v, off = rd_f64(data, off)
        floats.append(v)
    for _ in range(n_strings):
        s, off = rd_str(data, off)
        strings.append(s)
    code = data[off:off + code_size]
    if len(code) != code_size:
        raise SystemExit("Truncated code section")

    # v2 proc-name map after the code section: u16 count, then (u16 id, u16 str)
    proc_names = {}
    off2 = off + code_size
    if ver >= 2 and off2 + 2 <= len(data):
        n_names, _ = rd_u16(data, off2)
        off2 += 2
        for _ in range(n_names):
            pid, off2 = rd_u16(data, off2)
            sidx, off2 = rd_u16(data, off2)
            if sidx < len(strings):
                proc_names[pid] = strings[sidx]

    return {
        'version': ver,
        'flags': flags,
        'n_globals': n_globals,
        'ints': ints,
        'floats': floats,
        'strings': strings,
        'code': code,
        'proc_names': proc_names,
    }


def disassemble(code: bytes, strings: List[str], ref, start: int = 0, count: int | None = None,
                proc_names: dict | None = None):
    proc_names = proc_names or {}
    i = start
    out = []
    n = 0
    while i < len(code):
        op = code[i]
        name = ref.op_code_to_name.get(op, f"OP_0x{op:02x}")
        imm = ref.op_imm_bytes.get(op, 0)
        ip0 = i
        i += 1
        args = ""

        if i + imm > len(code):
            args = "<truncated>"
            out.append((ip0, name, args))
            break

        if name in ("PUSHI", "PUSHF", "PUSHS", "LOADG", "STOREG", "PROCDEL"):
            idx = struct.unpack_from('<H', code, i)[0]
            i += 2
            if name == "PUSHS" and idx < len(strings):
                args = f"{idx} ; \"{strings[idx]}\""
            else:
                args = str(idx)
        elif name in ("JMP", "JT", "JF"):
            rel = struct.unpack_from('<i', code, i)[0]
            i += 4
            tgt = ip0 + 1 + 4 + rel
            args = f"{rel:+d}  ; -> {tgt}"
        elif name == "HOST":
            hid = struct.unpack_from('<H', code, i)[0]
            argc = code[i+2]
            i += 3
            hname = ref.host_id_to_name.get(hid, f"HOST_{hid}")
            args = f"{hname}({hid}) argc={argc}"
        elif name == "PROCSET":
            proc_id = struct.unpack_from('<H', code, i)[0]
            pargc = code[i+2]
            addr = struct.unpack_from('<I', code, i+3)[0]
            i += 7
            args = f"proc id={proc_id} argc={pargc} addr={addr}"
            if proc_id in proc_names:
                args += f" name={proc_names[proc_id]}"
        elif name == "CALLP":
            proc_id = struct.unpack_from('<H', code, i)[0]
            pargc = code[i+2]
            i += 3
            args = f"proc id={proc_id} argc={pargc}"
            if proc_id in proc_names:
                args += f" name={proc_names[proc_id]}"
        elif name == "ARG":
            idx = code[i]
            i += 1
            args = str(idx)
        else:
            if imm:
                raw = code[i:i+imm]
                i += imm
                args = raw.hex()

        out.append((ip0, name, args))
        n += 1
        if count is not None and n >= count:
            break
    return out


def main():
    ap = argparse.ArgumentParser(description="BCVM disassembler")
    ap.add_argument('file', help='.bc file')
    ap.add_argument('--show-consts', action='store_true', help='dump constant pools')
    ap.add_argument('--start', type=int, default=0, help='start ip')
    ap.add_argument('--count', type=int, default=None, help='max instructions')
    args = ap.parse_args()

    repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
    ref = load_ref(repo_root)
    bc = load_bc(args.file)

    if args.show_consts:
        print(f"version={bc['version']} flags={bc['flags']} globals={bc['n_globals']}")
        print(f"ints({len(bc['ints'])})={bc['ints']}")
        print(f"floats({len(bc['floats'])})={bc['floats']}")
        print(f"strings({len(bc['strings'])})={bc['strings']}")
        print("-")

    for ip, name, a in disassemble(bc['code'], bc['strings'], ref, args.start, args.count,
                                  bc.get('proc_names', {})):
        if a:
            print(f"{ip:04d}: {name:<8} {a}")
        else:
            print(f"{ip:04d}: {name}")


if __name__ == '__main__':
    main()
