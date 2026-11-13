#!/usr/bin/env python3
"""taramis_lang.py — branded entrypoint for the V1 compiler.

This repository historically used `tools/mbc1.py` and the `.mbc1` extension.

For the rebranding, the language is exposed as **taramis-lang** with the
extension **.tlg**.

This script is a thin wrapper around `tools/mbc1.py` that:
- accepts `.tlg` inputs
- keeps the same CLI flags

Example:
  python3 tools/taramis_lang.py agents/taramis_agent.tlg -o agents/taramis_agent.bc --globals-base 128
"""

from __future__ import annotations

import os
import runpy
import sys


def main() -> int:
    # Allow .tlg as an alias for .mbc1
    if len(sys.argv) >= 2 and sys.argv[1].endswith(".tlg"):
        # mbc1 compiler doesn't care about extension, but some docs/scripts do.
        pass
    here = os.path.dirname(os.path.abspath(__file__))
    mbc1_path = os.path.join(here, "mbc1.py")
    sys.argv[0] = mbc1_path
    runpy.run_path(mbc1_path, run_name="__main__")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
