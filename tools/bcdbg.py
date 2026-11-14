#!/usr/bin/env python3
"""Very small interactive debugger / inspector for BCVM .bc files.

This tool does NOT execute hostcalls. It's an interactive disassembly navigator
useful to inspect control flow, immediates, imported procedures, etc.

For runtime tracing, use: ./cuber --trace <file.bc> (if enabled).
"""

from __future__ import annotations

import argparse
import os

from refparse import load_ref
from bcdis import load_bc, disassemble


def main():
    ap = argparse.ArgumentParser(description="BCVM interactive inspector")
    ap.add_argument('file', help='.bc file')
    ap.add_argument('--ip', type=int, default=0, help='start ip')
    args = ap.parse_args()

    repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
    ref = load_ref(repo_root)
    bc = load_bc(args.file)
    ip = args.ip

    print("Commands: l [n]=list, n=next, j <ip>=jump, c=consts, q=quit")
    while True:
        line = input(f"bcdbg ip={ip}> ").strip()
        if not line:
            line = 'l 8'
        parts = line.split()
        cmd = parts[0]

        if cmd in ('q', 'quit', 'exit'):
            return

        if cmd in ('c', 'consts'):
            print(f"globals={bc['n_globals']} version={bc['version']} flags={bc['flags']}")
            print(f"ints({len(bc['ints'])})={bc['ints']}")
            print(f"floats({len(bc['floats'])})={bc['floats']}")
            print(f"strings({len(bc['strings'])})={bc['strings']}")
            continue

        if cmd in ('j', 'jump'):
            if len(parts) < 2:
                print('usage: j <ip>')
                continue
            ip = int(parts[1], 0)
            continue

        if cmd in ('l', 'list'):
            n = int(parts[1]) if len(parts) > 1 else 8
            for off, name, a in disassemble(bc['code'], bc['strings'], ref, ip, n):
                if a:
                    print(f"{off:04d}: {name:<8} {a}")
                else:
                    print(f"{off:04d}: {name}")
            continue

        if cmd in ('n', 'next'):
            rows = disassemble(bc['code'], bc['strings'], ref, ip, 1)
            if not rows:
                print('EOF')
                continue
            off, name, _ = rows[0]
            imm = ref.op_imm_bytes.get(bc['code'][off], 0)
            ip = off + 1 + imm
            continue

        print('unknown command')


if __name__ == '__main__':
    main()
