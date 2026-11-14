#!/usr/bin/env python3
"""Feature test: dynamic listeners, sqlite state, remote bake, completion.

Covers what test_taramis_e2e.py does not:
- listeners opened/closed at runtime through the operator client
- the sqlite state db (agent sessions, job history, listener persistence)
- listener restore across a server restart (no --port given)
- `bake` through the client: configured agent bytecode fetched back
- the remote-completion control verb (_comp)

Usage: python3 tools/test_server_features.py [--mbc build/mbc]
Exit code 0 = all checks passed.
"""
from __future__ import annotations

import re
import shutil
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def compile_agent(tmp: Path, port: int, mbc: str) -> Path:
    src = (REPO / "agents" / "taramis_agent.tlg").read_text(encoding="utf-8")
    src = src.replace('config.set("C2", "PORT", "9001")',
                      f'config.set("C2", "PORT", "{port}")')
    tlg = tmp / f"agent_{port}.tlg"
    tlg.write_text(src, encoding="utf-8")
    bc = tmp / f"agent_{port}.bc"
    r = subprocess.run(
        [sys.executable, str(REPO / "tools" / "taramis_lang.py"),
         str(tlg), "-o", str(bc), "--globals-base", "128"],
        capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError("agent compile failed: " + r.stdout + r.stderr)
    return bc


def client_cmd(ctl_port: int, *cmds: str, cwd: Path) -> str:
    r = subprocess.run(
        [sys.executable, "-u", str(REPO / "server" / "taramis_client.py"),
         "-p", str(ctl_port), *sum((["-c", c] for c in cmds), [])],
        capture_output=True, text=True, timeout=60, cwd=str(cwd))
    return r.stdout


def main() -> int:
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("--mbc", default=str(REPO / "build" / "mbc"))
    args = ap.parse_args()

    tmp = Path(tempfile.mkdtemp(prefix="taramis_feat_"))
    failures: list[str] = []
    db_path = tmp / "state.db"
    ctl_port = free_port()
    srv = None

    # Phase 1: headless server, NO listener prechosen, NO --port at all.
    srv = subprocess.Popen(
        [sys.executable, "-u", str(REPO / "server" / "taramis_server.py"),
         "--ctl", str(ctl_port), "--headless", "--db", str(db_path)],
        stdout=open(tmp / "srv1.log", "wb"), stderr=subprocess.STDOUT)
    time.sleep(1.0)

    out = client_cmd(ctl_port, "listen", "db", cwd=tmp)
    if "no listeners open" not in out:
        failures.append(f"phase1: expected no listeners, got: {out[:200]!r}")

    # Open a TCP listener at runtime, then check LISTEN and the db row.
    agent_port = free_port()
    out = client_cmd(ctl_port, f"listen open tcp {agent_port}", "listen",
                     cwd=tmp)
    print("[feat] listen open tcp:", out.strip().splitlines()[0])
    if f"0.0.0.0:{agent_port}" not in out or "tcp" not in out:
        failures.append(f"phase1: listener not listed: {out[:200]!r}")

    # Close + reopen: the db must stay consistent (close removes the row).
    out = client_cmd(ctl_port, f"listen close {agent_port}", "listen",
                     cwd=tmp)
    if f"closed" not in out or "no listeners open" not in out:
        failures.append(f"phase1: close/listen output unexpected: {out[:200]!r}")
    out = client_cmd(ctl_port, f"listen open tcp {agent_port}", cwd=tmp)

    # HTTP listener on the fly, used by the agent right after.
    http_port = free_port()
    out = client_cmd(ctl_port, f"listen open http {http_port}", "listen",
                     cwd=tmp)
    if f"0.0.0.0:{http_port}" not in out or "http" not in out:
        failures.append(f"phase1: http listener not listed: {out[:300]!r}")

    # Agent connects to the runtime-opened TCP listener.
    bc = compile_agent(tmp, agent_port, args.mbc)
    agent = subprocess.Popen([args.mbc, str(bc)],
                             stdout=open(tmp / "agent.log", "wb"),
                             stderr=subprocess.STDOUT)
    ok = False
    for _ in range(30):
        time.sleep(0.4)
        out = client_cmd(ctl_port, "agents", cwd=tmp)
        if "platform=linux" in out:
            ok = True
            break
    if not ok:
        failures.append(f"phase1: agent never connected to the dynamic listener: {out[:200]!r}")
    else:
        print("[feat] agent connected through a runtime-opened listener")

    # A job must land in the sqlite jobs table, with its output.
    out = client_cmd(ctl_port, "use 1", "pwd", cwd=tmp)
    try:
        conn = sqlite3.connect(db_path)
        rows = conn.execute("SELECT platform, transport FROM agents").fetchall()
        jobs = conn.execute("SELECT aid, jid, descr, output FROM jobs").fetchall()
        lis = conn.execute("SELECT transport, port, open FROM listeners").fetchall()
        conn.close()
    except sqlite3.Error as e:
        failures.append(f"phase1: sqlite error: {e}")
        rows, jobs, lis = [], [], []
    if not any(r[0] == "linux" for r in rows):
        failures.append(f"phase1: agent session not recorded in the db: {rows}")
    if not jobs or not any("pwd" in j[2] and str(REPO) in (j[3] or "") for j in jobs):
        failures.append(f"phase1: job history missing/wrong: {jobs[:3]!r}")
    else:
        print("[feat] sqlite job history ok (agent + job rows present)")
    if not any(t[0] == "tcp" and t[1] == agent_port and t[2] == 1 for t in lis):
        failures.append(f"phase1: listener not persisted: {lis}")

    # Remote completion (_comp through the control protocol).
    comp = _comp_probe(ctl_port, "c2 ")
    if not any(x in comp for x in ("show", "set")):
        failures.append(f"phase1: remote completion for 'c2 ' empty: {comp!r}")
    else:
        print("[feat] remote completion ok (c2 subcommands)")

    # bake: configured agent bytecode, fetched back to the client cwd.
    bake_cwd = tmp / "bakeout"
    bake_cwd.mkdir()
    out = client_cmd(ctl_port,
                     "bake linux format=bc host=10.9.8.7 port=4242 "
                     "transport=http poll=1234 jitter=55",
                     cwd=bake_cwd)
    bc_artifacts = sorted(bake_cwd.glob("taramis-agent-*.bc"))
    if not bc_artifacts or not out.count("artifact") >= 1:
        failures.append(f"phase1: bake bc artifact missing: {out[:300]!r}")
    else:
        magic = bc_artifacts[0].read_bytes()[:4]
        if magic not in (b"BCVM", b"MVCB"):
            failures.append(f"phase1: baked .bc has bad magic: {magic!r}")
        else:
            print(f"[feat] bake bc ok ({bc_artifacts[0].name}, fetched to client)")

    srv.terminate()
    srv.wait(timeout=5)
    agent.terminate()

    # Phase 2: restart with the same db, NO --port: the listener must be
    # restored and a fresh agent connects to the same port.
    srv = subprocess.Popen(
        [sys.executable, "-u", str(REPO / "server" / "taramis_server.py"),
         "--ctl", str(ctl_port), "--headless", "--db", str(db_path)],
        stdout=open(tmp / "srv2.log", "wb"), stderr=subprocess.STDOUT)
    time.sleep(1.0)
    out = client_cmd(ctl_port, "listen", cwd=tmp)
    if f"0.0.0.0:{agent_port}" not in out:
        failures.append(f"phase2: listener not restored after restart: {out[:300]!r}")
    else:
        print("[feat] listener restored across a server restart (state db)")

    if not failures:
        agent2 = subprocess.Popen([args.mbc, str(bc)],
                                  stdout=open(tmp / "agent2.log", "wb"),
                                  stderr=subprocess.STDOUT)
        ok = False
        for _ in range(30):
            time.sleep(0.4)
            out = client_cmd(ctl_port, "agents", cwd=tmp)
            if "platform=linux" in out:
                ok = True
                break
        if ok:
            print("[feat] agent connected to the restored listener")
        else:
            failures.append("phase2: agent never connected to the restored listener")
        agent2.terminate()

    srv.terminate()
    srv.wait(timeout=5)

    if failures:
        print("[feat] FAILURES:")
        for f in failures:
            print("  -", f)
        print(f"[feat] logs kept in {tmp}")
        return 1
    print("[feat] all checks passed")
    shutil.rmtree(tmp, ignore_errors=True)
    return 0


def _comp_probe(ctl_port: int, line: str) -> list[str]:
    """Talk the control protocol directly for one _comp request."""
    s = socket.create_connection(("127.0.0.1", ctl_port), timeout=5)
    try:
        s.sendall(f"_comp {len(line)} {len(line)} {line}\n".encode())
        buf = b""
        while not buf.endswith(b".\n"):
            chunk = s.recv(4096)
            if not chunk:
                break
            buf += chunk
        return buf.decode("utf-8", "replace").splitlines()[:-1]
    finally:
        s.close()


if __name__ == "__main__":
    raise SystemExit(main())
