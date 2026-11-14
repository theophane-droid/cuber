#!/usr/bin/env python3
"""Convert a .bc binary into a C source file containing a byte array.

This is used to embed a payload into the cuber runner binary.

Usage:
  python3 tools/embed_bc.py --input payload.bc --output embed_payload_bc.c \
    --symbol BCVM_EMBED_PAYLOAD_BC --length_symbol BCVM_EMBED_PAYLOAD_BC_LEN \
    --section .bcvm_payload
"""

import argparse
import os


def chunk_bytes(data, chunk=12):
    for i in range(0, len(data), chunk):
        yield data[i:i+chunk]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--input", required=True)
    ap.add_argument("--output", required=True)
    ap.add_argument("--symbol", default="BCVM_EMBED_PAYLOAD_BC")
    ap.add_argument("--length_symbol", default="BCVM_EMBED_PAYLOAD_BC_LEN")
    ap.add_argument("--section", default=".bcvm_payload")
    args = ap.parse_args()

    with open(args.input, "rb") as f:
        data = f.read()

    sec = args.section
    sym = args.symbol
    lensym = args.length_symbol

    # C source with best-effort portable section placement.
    out_dir = os.path.dirname(os.path.abspath(args.output))
    os.makedirs(out_dir, exist_ok=True)

    with open(args.output, "w", encoding="utf-8") as o:
        o.write('#include "embed_payload_bc.h"\n')
        o.write('#include <stddef.h>\n\n')
        o.write('/* Auto-generated from %s. Do not edit. */\n\n' % os.path.basename(args.input))

        o.write('#if defined(_MSC_VER)\n')
        o.write('#  pragma section("%s", read)\n' % sec)
        o.write('#  define BCVM_SECTION __declspec(allocate("%s"))\n' % sec)
        o.write('#elif defined(__GNUC__) || defined(__clang__)\n')
        o.write('#  define BCVM_SECTION __attribute__((section("%s"), used))\n' % sec)
        o.write('#else\n')
        o.write('#  define BCVM_SECTION\n')
        o.write('#endif\n\n')

        o.write('BCVM_SECTION const unsigned char %s[] = {\n' % sym)
        if data:
            for ch in chunk_bytes(data):
                o.write('  ' + ', '.join('0x%02X' % b for b in ch) + ',\n')
        else:
            o.write('  0x00,\n')
        o.write('};\n\n')
        o.write('const size_t %s = %d;\n' % (lensym, len(data)))

if __name__ == "__main__":
    main()
