#!/usr/bin/env python3
"""Memory-seal regression check (anti-dump audit).

Spawns the Release interpreter on a tiny module that holds a distinctive
sentinel string in its pool, has the VM read it (so we prove the accessor
still works), then idles in a loop while this script dumps the WHOLE
readable address space of that child via /proc/<pid>/mem.

PASS criteria:
  - the sentinel was printed to stdout (sealed strings still work), and
  - the sentinel string is NOT present anywhere in the idle memory image, and
  - the probe's raw code section bytes are NOT present in the memory image
    (module code is sealed at rest, like pool strings).

This is exactly what a blue-team memory acquisition would see: at rest,
sealed pool strings are just XOR keystream noise.

Linux-only (needs ptrace on a direct child); skipped elsewhere.
"""

import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
CUBER = REPO / "build_small" / "cuber"
SENTINEL = "TARNIS-SEAL-SENTINEL-864213"


def fail(msg: str):
    print(f"[mem-seal] FAIL: {msg}")
    sys.exit(1)


def main():
    if not CUBER.exists():
        print("[mem-seal] skipped (no build_small/cuber)")
        return
    if sys.platform != "linux":
        print("[mem-seal] skipped (linux-only)")
        return

    import tempfile
    import os
    sys.path.insert(0, str(REPO / "tools"))
    import bcasm  # noqa: E402

    with tempfile.TemporaryDirectory() as td:
        tdp = Path(td)
        asm = tdp / "seal_probe.bcasm"
        bc = tdp / "seal_probe.bc"
        # print the sentinel (exercises decrypt-on-access), keep it in a
        # global, then idle forever: the dump must NOT contain plaintext.
        asm.write_text(
            f"PUSHS \"{SENTINEL}\"\n"
            f"STOREG 0\n"
            f"LOADG 0\n"
            f"HOST PRINT 1\n"
            f"IDLE:\n"
            f"PUSHI 200\n"
            f"HOST SLEEP_MS 1\n"
            f"JMP IDLE\n"
        )
        bcasm.assemble(str(asm), str(bc))

        out = tempfile.NamedTemporaryFile(delete=False)
        # stdbuf: the probe idles forever, so libc would never flush stdout;
        # force line buffering to capture the printed sentinel up front.
        p = subprocess.Popen(["stdbuf", "-o0", str(CUBER), str(bc)],
                             stdout=out, stderr=subprocess.DEVNULL)
        out.close()
        try:
            time.sleep(0.4)
            if p.poll() is not None:
                fail(f"interpreter exited early rc={p.returncode}")
            printed = Path(out.name).read_text()
            if SENTINEL not in printed:
                fail(f"sentinel not printed (accessor broken): {printed[:120]!r}")

            with open(f"/proc/{p.pid}/mem", "rb") as mem:
                scanned = 0
                # Raw code section of the probe module. If the code were at
                # rest in plaintext, these exact bytes would show in the heap.
                import struct
                raw = bc.read_bytes()
                (_, _, _, n_i, n_f, n_s, _, code_size) = \
                    struct.unpack_from("<IBBHHHHI", raw)
                off = 18 + n_i * 8 + n_f * 8
                for _ in range(n_s):
                    (slen,) = struct.unpack_from("<I", raw, off)
                    off += 4 + slen
                code_plain = raw[off:off + code_size]
                assert len(code_plain) >= 16

                for line in open(f"/proc/{p.pid}/maps"):
                    parts = line.split()
                    if "r" not in parts[1]:
                        continue
                    lo, hi = (int(x, 16) for x in parts[0].split("-"))
                    if hi - lo > 64 * 1024 * 1024:  # preposterous, skip
                        continue
                    try:
                        mem.seek(lo)
                        buf = mem.read(hi - lo)
                    except (OSError, ValueError):
                        continue
                    scanned += hi - lo
                    if SENTINEL.encode() in buf:
                        fail("sentinel plaintext found in idle memory dump")
                    if code_plain in buf:
                        fail("module code plaintext found in idle memory dump")
            print(f"[mem-seal] OK: readable={scanned/1e6:.1f}MB scanned, "
                  "string + code sealed at rest, accessor working")
        finally:
            p.kill()
            p.wait()
            os.unlink(out.name)


if __name__ == "__main__":
    main()
