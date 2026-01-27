#!/usr/bin/env python3
"""Taramis management server (interactive CLI).

Design goals
------------
- Multiple agents can connect concurrently.
- Operator can "enter" an agent (like ssh) with `use <id>`.
- Jobs:
    - `runbc <file.bc|file.tlg>` / `bgbc <file.bc|file.tlg>`
- Convenience builtins (compiled to bytecode on the fly, using VM hostcalls):
    - `pwd`, `cd`, `ls`, `upload`, `download`

Wire protocol (TCP, line-oriented)
---------------------------------
Client -> Server:
  HELLO <platform>\n            # sent once after connect
  POLL\n
  OUT <hex_utf8>\n               # stdout/stderr stream (UTF-8, hex-encoded)
  DONE\n                         # marks the currently running job as done

Server -> Client (in response to POLL):
  NOOP\n
  <hex_bytecode>\n               # bytecode module blob hex; whitespace allowed

Notes
-----
- The agent treats any reply other than `NOOP` as bytecode hex.
- Some commands transfer binary via stdout using a sentinel prefix:
    __BINHEX__<hex>\n
  The CLI intercepts those lines and does not print them.
"""

from __future__ import annotations

import cmd
import os
import queue
import socket
import subprocess
import shlex
import tempfile
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, Optional, List, Tuple


REPO_ROOT = Path(__file__).resolve().parents[1]


def _readline(sock: socket.socket) -> Optional[bytes]:
    buf = bytearray()
    while True:
        try:
            chunk = sock.recv(1)
        except OSError:
            return None
        if not chunk:
            return None
        buf += chunk
        if chunk == b"\n":
            return bytes(buf)


def _sendall(sock: socket.socket, data: bytes) -> None:
    view = memoryview(data)
    while view:
        n = sock.send(view)
        view = view[n:]


def _hex(data: bytes) -> str:
    return data.hex()


def _unhex(hex_s: str) -> bytes:
    return bytes.fromhex(hex_s)


def _compile_tlg_to_bc(tlg_path: Path) -> bytes:
    """Compile a .tlg file to .bc using the repo compiler."""
    tlg_path = tlg_path.resolve()
    with tempfile.TemporaryDirectory() as td:
        out_bc = Path(td) / (tlg_path.stem + ".bc")
        cmdline = [
            "python3",
            str(REPO_ROOT / "tools" / "taramis_lang.py"),
            str(tlg_path),
            "-o",
            str(out_bc),
        ]
        r = subprocess.run(cmdline, cwd=str(REPO_ROOT), capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError(
                "tlg compilation failed:\n" + r.stdout + ("\n" if r.stdout else "") + r.stderr
            )
        return out_bc.read_bytes()


def _render_template(template_path: Path, **repl: str) -> str:
    s = template_path.read_text(encoding="utf-8")
    for k, v in repl.items():
        s = s.replace(k, v)
    return s


def _compile_template(template_path: Path, **repl: str) -> bytes:
    rendered = _render_template(template_path, **repl)
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td) / "tmp.tlg"
        tmp.write_text(rendered, encoding="utf-8")
        return _compile_tlg_to_bc(tmp)


def _complete_path(text: str, exts: Optional[Tuple[str, ...]] = None) -> List[str]:
    """Simple local filesystem completion."""
    if not text:
        text = "./"
    p = Path(text)
    base = p.parent if p.parent != Path(".") else Path(".")
    prefix = p.name
    out: List[str] = []
    try:
        for child in base.iterdir():
            name = str(child)
            if not child.name.startswith(prefix):
                continue
            if child.is_dir():
                out.append(name + os.sep)
            else:
                if exts is None or child.suffix.lower() in exts:
                    out.append(name)
    except OSError:
        return []
    return sorted(out)


@dataclass
class Job:
    jid: int
    desc: str
    bc_hex: str
    args: List[str] = field(default_factory=list)
    state: str = "queued"  # queued|running|done


@dataclass
class Agent:
    aid: int
    sock: socket.socket
    addr: Tuple[str, int]
    platform: str = "unknown"  # "linux"|"windows"|"unknown"
    jobs: List[Job] = field(default_factory=list)
    out_q: "queue.Queue[str]" = field(default_factory=queue.Queue)
    bin_q: "queue.Queue[str]" = field(default_factory=queue.Queue)  # __BINHEX__ payloads
    lock: threading.Lock = field(default_factory=threading.Lock)
    next_jid: int = 1

    def enqueue_bc(self, bc_blob: bytes, desc: str, args: Optional[List[str]] = None) -> int:
        with self.lock:
            jid = self.next_jid
            self.next_jid += 1
            j = Job(jid=jid, desc=desc, bc_hex=_hex(bc_blob) + "\n", args=args or [])
            self.jobs.append(j)
            return jid

    def _pop_next_queued(self) -> Optional[Job]:
        with self.lock:
            for j in self.jobs:
                if j.state == "queued":
                    j.state = "running"
                    return j
        return None

    def mark_done(self) -> None:
        with self.lock:
            for j in self.jobs:
                if j.state == "running":
                    j.state = "done"
                    return

    def is_done(self, jid: int) -> bool:
        with self.lock:
            return any(j.jid == jid and j.state == "done" for j in self.jobs)


class ServerState:
    def __init__(self) -> None:
        self.agents: Dict[int, Agent] = {}
        self._aid = 1
        self.lock = threading.Lock()

    def add_agent(self, sock: socket.socket, addr: Tuple[str, int]) -> Agent:
        with self.lock:
            aid = self._aid
            self._aid += 1
            a = Agent(aid=aid, sock=sock, addr=addr)
            self.agents[aid] = a
            return a

    def remove_agent(self, aid: int) -> None:
        with self.lock:
            self.agents.pop(aid, None)

    def get(self, aid: int) -> Optional[Agent]:
        with self.lock:
            return self.agents.get(aid)

    def list_agents(self) -> List[Agent]:
        with self.lock:
            return list(self.agents.values())


class AgentThread(threading.Thread):
    def __init__(self, st: ServerState, agent: Agent):
        super().__init__(daemon=True)
        self.st = st
        self.agent = agent
        self._stop = threading.Event()

    def run(self) -> None:
        sock = self.agent.sock
        while not self._stop.is_set():
            line_b = _readline(sock)
            if line_b is None:
                break
            line = line_b.decode("utf-8", errors="replace")

            if line.startswith("HELLO "):
                self.agent.platform = line[6:].strip() or "unknown"
                continue

            if line == "POLL\n":
                j = self.agent._pop_next_queued()
                if j is None:
                    _sendall(sock, b"NOOP\n")
                else:
                    if j.args:
                        # JOB header: args are UTF-8 hex-encoded tokens.
                        parts = ["JOB"] + [_hex(a.encode("utf-8")) for a in j.args]
                        header = (" ".join(parts) + "\n").encode("utf-8")
                        _sendall(sock, header)
                    _sendall(sock, j.bc_hex.encode("utf-8"))
                continue

            if line.startswith("OUT "):
                hex_payload = line[4:].strip()
                try:
                    msg = _unhex(hex_payload).decode("utf-8", errors="replace")
                except Exception:
                    msg = "[bad OUT payload]"

                # Binary framing (download)
                if msg.startswith("__BINHEX__"):
                    self.agent.bin_q.put(msg[len("__BINHEX__") :].strip())
                else:
                    self.agent.out_q.put(msg)
                continue

            if line == "DONE\n":
                self.agent.mark_done()
                continue

            # unknown lines: ignore

        try:
            sock.close()
        except OSError:
            pass
        self.st.remove_agent(self.agent.aid)


class TaramisCLI(cmd.Cmd):
    intro = "Taramis server CLI. Type help or ? to list commands."

    def __init__(self, st: ServerState):
        super().__init__()
        self.st = st
        self.cur_agent: Optional[int] = None
        self._tail_thread = threading.Thread(target=self._tail_loop, daemon=True)
        self._tail_thread.start()

    @property
    def prompt(self) -> str:
        if self.cur_agent is None:
            return "taramis> "
        return f"taramis(agent:{self.cur_agent})> "

    def _tail_loop(self) -> None:
        # Prints agent outputs opportunistically without blocking the CLI.
        while True:
            time.sleep(0.05)
            a = self.st.get(self.cur_agent) if self.cur_agent else None
            if not a:
                continue
            try:
                msg = a.out_q.get_nowait()
            except queue.Empty:
                continue
            print(msg, end="")

    # ---- top-level navigation

    def do_agents(self, arg: str) -> None:
        """agents

List connected agents."""
        agents = self.st.list_agents()
        if not agents:
            print("(no agents)")
            return
        for a in agents:
            print(f"{a.aid}: {a.addr[0]}:{a.addr[1]}  platform={a.platform}  jobs={len(a.jobs)}")

    def do_use(self, arg: str) -> None:
        """use <agent_id>

Enter an agent session."""
        try:
            aid = int(arg.strip())
        except ValueError:
            print("usage: use <agent_id>")
            return
        if not self.st.get(aid):
            print("unknown agent")
            return
        self.cur_agent = aid

    def do_back(self, arg: str) -> None:
        """back

Leave current agent session."""
        self.cur_agent = None

    def do_exit(self, arg: str) -> bool:
        """exit

Quit the server CLI."""
        return True

    do_quit = do_exit

    # ---- agent session helpers

    def _require_agent(self) -> Optional[Agent]:
        if self.cur_agent is None:
            print("not in an agent session; use: use <id>")
            return None
        a = self.st.get(self.cur_agent)
        if not a:
            print("agent disconnected")
            self.cur_agent = None
            return None
        return a

    def _run_and_wait(self, a: Agent, bc: bytes, desc: str, timeout_s: float = 60.0) -> int:
        jid = a.enqueue_bc(bc, desc)
        print(f"queued job [{jid}]")
        t0 = time.time()
        while True:
            if a.is_done(jid):
                return jid
            if time.time() - t0 > timeout_s:
                print("(timeout waiting for job)")
                return jid
            time.sleep(0.05)

    # ---- jobs

    def do_jobs(self, arg: str) -> None:
        """jobs

List jobs for the current agent."""
        a = self._require_agent()
        if not a:
            return
        with a.lock:
            if not a.jobs:
                print("(no jobs)")
                return
            for j in a.jobs:
                print(f"[{j.jid}] {j.state:7s}  {j.desc}")

    def do_fg(self, arg: str) -> None:
        """fg <job_id>

Follow agent output until the specified job is done."""
        a = self._require_agent()
        if not a:
            return
        try:
            jid = int(arg.strip())
        except ValueError:
            print("usage: fg <job_id>")
            return
        while True:
            try:
                msg = a.out_q.get(timeout=0.1)
                print(msg, end="")
            except queue.Empty:
                pass
            if a.is_done(jid):
                return

    # ---- bytecode execution (.bc or .tlg)

    def do_runbc(self, arg: str) -> None:
        """runbc <path.bc|path.tlg>

Send a .bc module (or compile+send a .tlg) to the agent and wait for completion."""
        a = self._require_agent()
        if not a:
            return
        parts = shlex.split(arg)
        if not parts:
            print("usage: runbc <path.bc|path.tlg> [args...]")
            return
        p = parts[0]
        argv = parts[1:]
        path = Path(p)
        if not path.exists():
            print("file not found")
            return
        try:
            blob = _compile_tlg_to_bc(path) if path.suffix.lower() == ".tlg" else path.read_bytes()
        except Exception as e:
            print(str(e))
            return
        jid = a.enqueue_bc(blob, f"runbc {p}", args=argv)
        print(f"queued job [{jid}]")
        self.do_fg(str(jid))

    def complete_runbc(self, text: str, line: str, begidx: int, endidx: int) -> List[str]:
        return _complete_path(text, exts=(".bc", ".tlg"))

    def do_bgbc(self, arg: str) -> None:
        """bgbc <path.bc|path.tlg>

Send a .bc module (or compile+send a .tlg) to the agent in background."""
        a = self._require_agent()
        if not a:
            return
        parts = shlex.split(arg)
        if not parts:
            print("usage: bgbc <path.bc|path.tlg> [args...]")
            return
        p = parts[0]
        argv = parts[1:]
        path = Path(p)
        if not path.exists():
            print("file not found")
            return
        try:
            blob = _compile_tlg_to_bc(path) if path.suffix.lower() == ".tlg" else path.read_bytes()
        except Exception as e:
            print(str(e))
            return
        jid = a.enqueue_bc(blob, f"bgbc {p}", args=argv)
        print(f"queued job [{jid}]")

    def complete_bgbc(self, text: str, line: str, begidx: int, endidx: int) -> List[str]:
        return _complete_path(text, exts=(".bc", ".tlg"))

    # ---- builtins (compiled templates)

    def _tpl(self, a: Agent, name: str) -> Path:
        plat = a.platform if a.platform in ("linux", "windows") else "linux"
        return REPO_ROOT / "agents" / "builtins" / plat / f"{name}.tlg"

    def do_pwd(self, arg: str) -> None:
        """pwd

Print current working directory (agent-side)."""
        a = self._require_agent()
        if not a:
            return
        bc = _compile_template(self._tpl(a, "pwd"))
        jid = a.enqueue_bc(bc, "pwd")
        print(f"queued job [{jid}]")
        self.do_fg(str(jid))

    def do_fs(self, arg: str) -> None:
        """fs on [root] | fs off

Enable/disable agent filesystem access at runtime via config.set("POLY", "FS", ...).

Notes:
- This changes the agent VM policy from inside the VM.
- If you pass a root, it also sets FS root jail via "FSRT".
"""
        a = self._require_agent()
        if not a:
            return
        parts = shlex.split(arg)
        if not parts or parts[0] not in ("on", "off"):
            print("usage: fs on [root] | fs off")
            return
        mode = parts[0]
        root = parts[1] if len(parts) > 1 else ""
        name = "fs_on" if mode == "on" else "fs_off"
        bc = _compile_template(self._tpl(a, name), __ROOT__=root)
        jid = a.enqueue_bc(bc, f"fs {mode}")
        print(f"queued job [{jid}]")
        self.do_fg(str(jid))

    def do_cd(self, arg: str) -> None:
        """cd <path>

Change directory on the agent."""
        a = self._require_agent()
        if not a:
            return
        path = arg.strip().strip('"')
        if not path:
            print("usage: cd <path>")
            return
        bc = _compile_template(self._tpl(a, "cd"), __PATH__=path)
        jid = a.enqueue_bc(bc, f"cd {path}")
        print(f"queued job [{jid}]")
        self.do_fg(str(jid))

    def do_ls(self, arg: str) -> None:
        """ls [path]

List a directory on the agent."""
        a = self._require_agent()
        if not a:
            return
        path = arg.strip().strip('"') or "."
        bc = _compile_template(self._tpl(a, "ls"), __PATH__=path)
        jid = a.enqueue_bc(bc, f"ls {path}")
        print(f"queued job [{jid}]")
        self.do_fg(str(jid))

    def do_upload(self, arg: str) -> None:
        """upload <local_path> <remote_path>

Upload a local file to the agent."""
        a = self._require_agent()
        if not a:
            return
        parts = arg.strip().split()
        if len(parts) != 2:
            print("usage: upload <local_path> <remote_path>")
            return
        local_p = Path(parts[0]).expanduser()
        remote_p = parts[1]
        if not local_p.exists():
            print("local file not found")
            return
        data = local_p.read_bytes()
        bc = _compile_template(
            self._tpl(a, "upload"),
            __REMOTE__=remote_p,
            __DATA_HEX__=data.hex(),
        )
        jid = a.enqueue_bc(bc, f"upload {local_p} -> {remote_p}")
        print(f"queued job [{jid}]")
        self.do_fg(str(jid))

    def complete_upload(self, text: str, line: str, begidx: int, endidx: int) -> List[str]:
        # complete only the first argument (local path)
        parts = line.split()
        if len(parts) <= 2:
            return _complete_path(text)
        return []

    def do_download(self, arg: str) -> None:
        """download <remote_path> <local_path>

Download a remote file from the agent."""
        a = self._require_agent()
        if not a:
            return
        parts = arg.strip().split()
        if len(parts) != 2:
            print("usage: download <remote_path> <local_path>")
            return
        remote_p = parts[0]
        local_p = Path(parts[1]).expanduser()

        # clear any stale payloads
        try:
            while True:
                a.bin_q.get_nowait()
        except queue.Empty:
            pass

        bc = _compile_template(self._tpl(a, "download"), __REMOTE__=remote_p)
        jid = a.enqueue_bc(bc, f"download {remote_p} -> {local_p}")
        print(f"queued job [{jid}]")

        # wait for DONE + BINHEX
        t0 = time.time()
        payload: Optional[str] = None
        while True:
            if payload is None:
                try:
                    payload = a.bin_q.get(timeout=0.1)
                except queue.Empty:
                    pass
            if a.is_done(jid) and payload is not None:
                break
            if time.time() - t0 > 60.0:
                print("(timeout waiting for download)")
                return

        try:
            data = bytes.fromhex(payload)
        except ValueError:
            print("(bad BINHEX payload)")
            return
        local_p.parent.mkdir(parents=True, exist_ok=True)
        local_p.write_bytes(data)
        print(f"saved {len(data)} bytes to {local_p}")

    def complete_download(self, text: str, line: str, begidx: int, endidx: int) -> List[str]:
        # complete only the second argument (local path)
        parts = line.split()
        if len(parts) <= 2:
            return []
        if len(parts) == 3:
            return _complete_path(text)
        return []


def serve(host: str, port: int) -> None:
    st = ServerState()

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((host, port))
    srv.listen(64)

    def accept_loop() -> None:
        while True:
            c, addr = srv.accept()
            c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            a = st.add_agent(c, addr)
            t = AgentThread(st, a)
            t.start()

    threading.Thread(target=accept_loop, daemon=True).start()

    TaramisCLI(st).cmdloop()


if __name__ == "__main__":
    import argparse

    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=9001)
    args = ap.parse_args()
    serve(args.host, args.port)
