#!/usr/bin/env python3
"""End-to-end test: SUSTAINED agent chaining (link mode) over a slow-relay C2.

The minimal chaining check in test_cube_e2e.py bakes the relay with the
default 200 ms poll, which is the one regime in which the OLD relay code
appeared to work: children were serviced once per relay cycle, just fast
enough. This test bakes the relay with a realistic engagement profile
(poll 15 s + jitter) and proves that over a sustained window:

  - each chained child keeps ONE stable server session (no ghost sessions
    piling up at every reconnect),
  - jobs are delivered to chained agents with their output (sysinfo, and
  a second job after the sustained window),
  - upload/download round-trips through the relay,
  - two children are multiplexed through the same relay,
  - the same holds with an HTTP-beacon relay (upstream http transport).

Fails on the pre-fix code (ghost sessions, jobs never delivered).

Usage:  python3 tools/test_link_sustained.py
Exit code 0 = all checks passed. Runtime < 90 s.
"""
from __future__ import annotations

import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from testharness import read_all, free_port  # noqa: E402

FAILURES: list[str] = []
PROCS: list[subprocess.Popen] = []


def note(msg: str) -> None:
    print(f"[link-sustained] {msg}")


def fail(msg: str) -> None:
    FAILURES.append(msg)
    print(f"[link-sustained] FAIL: {msg}")


def spawn(cmd: list[str], log: Path) -> subprocess.Popen:
    p = subprocess.Popen(cmd, stdout=open(log, "wb"), stderr=subprocess.STDOUT)
    PROCS.append(p)
    return p


def compile_variant(tmp: Path, name: str, port: str, transport: str,
                     poll: int, jitter: int, link_port: str = "") -> Path:
    """Compile agents/cube_agent.cube with a specific C2 profile baked in."""
    src = (REPO / "agents" / "cube_agent.cube").read_text(encoding="utf-8")
    src = src.replace('config.set("C2", "PORT", "9001")',
                      f'config.set("C2", "PORT", "{port}")')
    src = src.replace('config.set("C2", "TRAN", "tcp")',
                      f'config.set("C2", "TRAN", "{transport}")')
    src = src.replace('config.set("C2", "POLL", 200)',
                      f'config.set("C2", "POLL", {poll})')
    src = src.replace('config.set("C2", "JITR", 0)',
                      f'config.set("C2", "JITR", {jitter})')
    if link_port:
        src = src.replace('config.set("C2", "LNKP", "")',
                          f'config.set("C2", "LNKP", "{link_port}")')
    cube = tmp / f"{name}.cube"
    cube.write_text(src, encoding="utf-8")
    bc = tmp / f"{name}.bc"
    r = subprocess.run(
        [sys.executable, str(REPO / "tools" / "cube_lang.py"),
         str(cube), "-o", str(bc), "--globals-base", "128"],
        capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"{name} compile failed: {r.stdout + r.stderr}")
    return bc


def client(ctl_port: int, *cmds: str, timeout: int = 60) -> str:
    argv = [sys.executable, "-u", str(REPO / "server" / "cube_client.py"),
            "-p", str(ctl_port)]
    for c in cmds:
        argv += ["-c", c]
    r = subprocess.run(argv, capture_output=True, text=True, timeout=timeout)
    return r.stdout


def link_sessions(ctl_port: int, relay_id: int) -> tuple[list[int], int]:
    """Ids of live 'via relay <id>' sessions, and the total session count."""
    out = client(ctl_port, "agents")
    ids, total = [], 0
    for ln in out.splitlines():
        m = re.match(r"[*\s]*(\d+)\s+\S+\s+platform=", ln)
        if not m:
            continue
        total += 1
        if f"via relay {relay_id}" in ln:
            ids.append(int(m.group(1)))
    return ids, total


def http_relay_id(ctl_port: int) -> int:
    """Session id of the (first) HTTP-beacon agent: the http relay."""
    out = client(ctl_port, "agents")
    for ln in out.splitlines():
        if "transport=http" in ln:
            m = re.match(r"[*\s]*(\d+)\s+\S+\s+platform=", ln)
            if m:
                return int(m.group(1))
    return -1


def wait_for_children(ctl_port: int, relay_id: int, want: int,
                       timeout: float = 30.0) -> list[int]:
    t0 = time.time()
    while time.time() - t0 < timeout:
        ids, _ = link_sessions(ctl_port, relay_id)
        if len(ids) >= want:
            return ids
        time.sleep(0.5)
    return []


def fg_job(ctl_port: int, aid: int, module: str,
           timeout: float = 20.0) -> tuple[str, bool]:
    """runbc on a chained session. Returns (output, delivered). The client
    is killed on timeout: on the pre-fix relay the job is queued forever,
    the fg follow would hang for its own 120 s patience - we cap it."""
    t0 = time.time()
    try:
        out = client(ctl_port, f"use {aid}", f"runbc {module}",
                     timeout=timeout)
    except subprocess.TimeoutExpired:
        return "(timed out waiting for the job)", False
    if "still running" in out or time.time() - t0 >= timeout - 0.5:
        return out, False
    return out, True


def close_wait_count(port: int) -> int:
    """Best-effort count of the relay's CLOSE-WAIT sockets on the link port."""
    try:
        r = subprocess.run(["ss", "-tn", "state", "close-wait"],
                           capture_output=True, text=True, timeout=5)
        return sum(1 for ln in r.stdout.splitlines() if f":{port} " in ln)
    except Exception:
        return -1


def main() -> int:
    tmp = Path(tempfile.mkdtemp(prefix="cube_link_"))
    cuber = str(REPO / "build" / "cuber")
    try:
        tcp_port, http_port, ctl_port = free_port(), free_port(), free_port()
        link1, link2 = free_port(), free_port()

        # -- phase A: tcp-upstream relay, two mux children, sustained window
        relay_bc = compile_variant(tmp, "relay", str(tcp_port), "tcp",
                                   poll=15000, jitter=2000,
                                   link_port=str(link1))
        child_bc = compile_variant(tmp, "child", str(link1), "tcp",
                                   poll=500, jitter=100)
        relay_bc2 = compile_variant(tmp, "relay_http", str(http_port), "http",
                                    poll=15000, jitter=2000,
                                    link_port=str(link2))
        child_bc2 = compile_variant(tmp, "child_http", str(link2), "tcp",
                                    poll=500, jitter=100)
        note("agents compiled (slow relays: poll 15s + jitter, children 500ms)")

        server = spawn(
            [sys.executable, "-u", str(REPO / "server" / "cube_server.py"),
             "--host", "127.0.0.1", "--port", str(tcp_port),
             "--http-port", str(http_port), "--ctl", str(ctl_port),
             "--db", "off"],
            tmp / "server.log")
        time.sleep(1.0)

        spawn([cuber, "-n", str(relay_bc)], tmp / "relay.log")
        time.sleep(1.0)
        child1 = spawn([cuber, "-n", str(child_bc)], tmp / "child1.log")
        child2 = spawn([cuber, "-n", str(child_bc)], tmp / "child2.log")

        ids = wait_for_children(ctl_port, relay_id=1, want=2)
        if len(ids) < 2:
            fail(f"chained children never appeared (got sessions: {ids})")
        else:
            note(f"2 children muxed through relay 1: sessions {ids}")

        aid1, aid2 = (ids + [0, 0])[:2]

        # Sustained window: 30 s of children polling a slow (15 s) relay.
        window = 30.0
        note(f"sustained window: {window:.0f}s "
             f"(~2 x {int(window / 0.6)} child cycles)")
        t0 = time.time()
        drift = False
        while time.time() - t0 < window:
            time.sleep(2.0)
            cur, _ = link_sessions(ctl_port, relay_id=1)
            if set(cur) - {aid1, aid2}:
                drift = True
                fail(f"ghost session(s) appeared during sustained window: "
                     f"{sorted(set(cur) - {aid1, aid2})}")
                break
        if not drift:
            cur, _ = link_sessions(ctl_port, relay_id=1)
            if set(cur) == {aid1, aid2}:
                note(f"session set still exactly {sorted(cur)} after "
                     f"{window:.0f}s (no ghosts, no churn)")
            else:
                fail(f"child sessions drifted: expected {aid1, aid2}, "
                     f"live now {cur}")

        if not FAILURES:
            # Job delivery to BOTH children (the pre-fix relay never
            # delivered a single chained job).
            out1, ok1 = fg_job(ctl_port, aid1, "sysinfo")
            if not ok1 or "platform" not in out1 or "ptr size" not in out1:
                fail(f"sysinfo through relay to child {aid1}: {out1[:200]!r}")
            else:
                note(f"job delivered to child {aid1} with output")
            out2, ok2 = fg_job(ctl_port, aid2, "sysinfo")
            if not ok2 or "ptr size" not in out2:
                fail(f"sysinfo through relay to child {aid2}: {out2[:200]!r}")
            else:
                note(f"job delivered to child {aid2} with output")

            # File transfer through the chained path.
            up = tmp / "linkfix_upload.bin"
            up.write_bytes(b"linkfix-payload\n" * 3000)   # ~51 KiB
            remote = str(tmp / "remote_copy.bin")
            back = tmp / "back_copy.bin"
            u = "(upload client timed out)"
            try:
                u = client(ctl_port, f"use {aid1}",
                           f"upload {up} {remote}", timeout=45)
            except subprocess.TimeoutExpired:
                pass
            if "upload" not in u and "job" not in u:
                fail(f"upload via relay: unexpected console reply {u[:200]!r}")
            dled = False
            for _ in range(3):
                client(ctl_port, f"use {aid1}",
                       f"download {remote} {back}", timeout=45)
                if back.exists() and back.read_bytes() == up.read_bytes():
                    dled = True
                    break
                time.sleep(1.0)
            if not dled:
                fail(f"upload/download via relay mismatch "
                     f"(got {len(back.read_bytes()) if back.exists() else 0} "
                     f"bytes, want {len(up.read_bytes())})")
            else:
                note(f"upload+download through relay ok ({len(up.read_bytes())} bytes)")

            # Sockets: no CLOSE-WAIT pile on the link listener.
            cw = close_wait_count(link1)
            if cw > 0:
                fail(f"{cw} CLOSE-WAIT sockets on the relay link port "
                     "(slot leak)")
            elif cw == 0:
                note("no CLOSE-WAIT on the relay link port (no slot leak)")

        # -- phase B: HTTP-beacon upstream relay --------------------------
        if not FAILURES:
            spawn([cuber, "-n", str(relay_bc2)], tmp / "relay_http.log")
            t0 = time.time()
            rid2 = -1
            while time.time() - t0 < 20.0:
                rid2 = http_relay_id(ctl_port)
                if rid2 > 0:
                    break
                time.sleep(0.5)
            if rid2 <= 0:
                fail("http-beacon relay never registered with the server")
            else:
                time.sleep(0.5)
                spawn([cuber, "-n", str(child_bc2)], tmp / "child_http.log")
                http_ids = wait_for_children(ctl_port, relay_id=rid2,
                                             want=1, timeout=40.0)
                if not http_ids:
                    fail("child behind the http-beacon relay never registered")
                else:
                    hb_aid = http_ids[0]
                    out, ok = fg_job(ctl_port, hb_aid, "whoami")
                    if not ok or ("uid=" not in out and "theo" not in out):
                        fail(f"job through the http relay (child {hb_aid}): "
                             f"{out[:200]!r}")
                    else:
                        note(f"http-beacon relay: job delivered to child "
                             f"{hb_aid} with output")
            cw2 = close_wait_count(link2)
            if cw2 > 0:
                fail(f"{cw2} CLOSE-WAIT on the http-relay link port")

        if FAILURES:
            print("[link-sustained] FAILURES:")
            for f in FAILURES:
                print("  -", f)
            for name in ("server.log", "relay.log", "relay_http.log",
                         "child1.log", "child2.log", "child_http.log"):
                log = read_all(tmp / name)
                tail = "\n".join(log.splitlines()[-12:])
                if tail:
                    print(f"[link-sustained] {name} tail:\n{tail}")
            print(f"[link-sustained] logs kept in {tmp}")
            return 1
        print("[link-sustained] all checks passed")
        shutil.rmtree(tmp, ignore_errors=True)
        return 0
    finally:
        for p in PROCS:
            if p.poll() is None:
                p.kill()


if __name__ == "__main__":
    raise SystemExit(main())
