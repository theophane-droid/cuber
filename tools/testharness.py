"""Shared helpers for the Python test harnesses (e2e, features, soak).

Importable sibling: every tool script's own directory is on sys.path
when it runs, so `from testharness import ...` just works.
"""

from __future__ import annotations

import socket
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]


def read_all(p, chunks: int = 8) -> str:
    """Read a text file, tolerating a not-yet-flushed writer."""
    for _ in range(chunks):
        try:
            return p.read_text(encoding="utf-8", errors="replace")
        except OSError:
            time.sleep(0.25)
    return ""


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def client_cmd(ctl_port: int, *cmds: str, cwd: Path) -> str:
    """Run the operator client in scripted mode; return its stdout."""
    r = subprocess.run(
        [sys.executable, "-u", str(REPO / "server" / "cube_client.py"),
         "-p", str(ctl_port), *sum((["-c", c] for c in cmds), [])],
        capture_output=True, text=True, timeout=60, cwd=str(cwd))
    return r.stdout


def compile_agent(tmp: Path, port: int) -> Path:
    """Compile agents/cube_agent.cube with another C2 port baked in."""
    src = (REPO / "agents" / "cube_agent.cube").read_text(encoding="utf-8")
    src = src.replace('config.set("C2", "PORT", "9001")',
                      f'config.set("C2", "PORT", "{port}")')
    cube = tmp / f"agent_{port}.cube"
    cube.write_text(src, encoding="utf-8")
    bc = tmp / f"agent_{port}.bc"
    r = subprocess.run(
        [sys.executable, str(REPO / "tools" / "cube_lang.py"),
         str(cube), "-o", str(bc), "--globals-base", "128"],
        capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError("agent compile failed: " + r.stdout + r.stderr)
    return bc
