"""Cube server core: agent protocol, shared state, console colors.

This module owns everything the server parts share:
- the agent wire protocol (HELLO/POLL/OUT/DONE, JOB dispatch)
- Job/Agent/ServerState and the per-agent connection thread
- CUBE job compilation (in-process) and module/template resolution
- the per-thread stdout router used by control-socket connections

Agent wire protocol (TCP or HTTP-beacon, line-oriented)
-------------------------------------------------------
Agent -> Server:
  HELLO <platform>\n            once after connect (or beacon id line)
  POLL\n                        request the next job

  OUT <hex_utf8>\n               stdout/stderr stream (UTF-8, hex-encoded)
  DONE\n                         marks the currently running job as done

Server -> Agent (in response to POLL):
  NOOP\n
  JOB <arghex> ...\n              optional runtime argv for the next job
  <hex_bytecode>\n               bytecode module blob; whitespace allowed

Notes
-----
- The agent treats any reply other than `NOOP` as bytecode hex.
- Some console commands transfer binary via stdout using a sentinel prefix:
    __BINHEX__<hex>\n
  The CLI intercepts those lines and does not print them.
"""

from __future__ import annotations

import os
import queue
import shlex
import socket
import sys
import tempfile
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, Optional, List, Tuple

# Frozen (PyInstaller) builds run from a temp extraction dir: the bundled
# read-only resources (agents/builtins, wrappers, include/) live there, so
# REPO_ROOT must point at the extraction dir instead of the source tree.
# Repo-only features (bake/embed_build.sh, which needs cmake) degrade in
# frozen mode by design.
_MEIPASS = getattr(sys, "_MEIPASS", None)
REPO_ROOT = Path(_MEIPASS) if _MEIPASS else Path(__file__).resolve().parents[1]

def _use_colors() -> bool:
    import sys
    return os.environ.get("NO_COLOR") is None and sys.stdout.isatty()


# Per-thread override for C: a control-socket thread sets it to True/False
# when its client announces color support; None falls back to the local
# tty check (the legacy behavior for the server's own console).
_COLOR_STATE = threading.local()

_ANSI_CODES = {
    "BOLD": "\033[1m",
    "DIM": "\033[2m",
    "GREEN": "\033[32m",
    "CYAN": "\033[36m",
    "YELLOW": "\033[33m",
    "RED": "\033[31m",
    "RESET": "\033[0m",
}


class _ColorMeta(type):
    """C.GREEN & co. resolve per thread: the remote client decides, not the
    server's own stdout. Only reached for names absent from the class body."""

    def __getattr__(cls, name: str) -> str:
        if name in _ANSI_CODES:
            on = getattr(_COLOR_STATE, "on", None)
            if on is None:
                on = _use_colors()
            return _ANSI_CODES[name] if on else ""
        raise AttributeError(name)


class C(metaclass=_ColorMeta):
    """ANSI color codes, disabled when not a color terminal (per thread)."""

    @staticmethod
    def set_thread_colors(on: Optional[bool]) -> None:
        """Set the color decision for THIS thread (True/False), or restore
        the automatic tty behavior with None."""
        _COLOR_STATE.on = on


class SockReader:
    """Buffered socket reader: lines or exact byte counts.

    Replaces the byte-at-a-time reader (one recv(1) syscall per byte:
    a dispatched job's hex bytecode cost tens of thousands of syscalls)
    and the identical private buffer class in cube_ctl.py.
    """

    def __init__(self, sock: socket.socket):
        self.sock = sock
        self.buf = b""

    def readline(self) -> Optional[bytes]:
        while b"\n" not in self.buf:
            try:
                chunk = self.sock.recv(65536)
            except OSError:
                return None
            if not chunk:
                return None
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return line

    def read(self, n: int) -> bytes:
        while len(self.buf) < n:
            try:
                chunk = self.sock.recv(65536)
            except OSError:
                break
            if not chunk:
                break
            self.buf += chunk
        data, self.buf = self.buf[:n], self.buf[n:]
        return data


def _sendall(sock: socket.socket, data: bytes) -> None:
    view = memoryview(data)
    while view:
        n = sock.send(view)
        view = view[n:]


def _hex(data: bytes) -> str:
    return data.hex()


def _unhex(hex_s: str) -> bytes:
    return bytes.fromhex(hex_s)


def _cube_compiler():
    """Import the CUBE compiler in-process (tools/cube_lang.py).

    In-process instead of a subprocess: job compilation is a frequent path
    and structured errors (CubeError with line/col) propagate to the caller.
    """
    tools_dir = str(REPO_ROOT / "tools")
    if tools_dir not in sys.path:
        sys.path.insert(0, tools_dir)
    import cube_lang  # type: ignore
    return cube_lang


def compile_cube_source(cube_path: Path, out_bc: Path,
                       proc_id_base: int = 3000, helper_base: int = 6000,
                       globals_base: int = 0) -> None:
    """Compile a .cube module to .bc in-process.

    Job modules are compiled with a dedicated procedure-ID namespace
    (3000/6000, globals base 0) so they can never collide with the procedures
    of the host program (the agent) that imports them; that host program is
    itself a CUBE module, compiled here with globals base 128 (see `bake`,
    server/cube_commands.py). The agent unloads the job range with
    PROC_CLEAR after each job.

    Raises RuntimeError whose message already contains the source location
    (e.g. "line 3, col 5: ...") so consoles can print it verbatim.
    """
    cube = _cube_compiler()
    try:
        cube.compile_file(
            str(cube_path.resolve()), str(out_bc),
            proc_id_base=proc_id_base, helper_base=helper_base,
            globals_base=globals_base,
        )
    except cube.CubeError as e:
        raise RuntimeError(f"cube compilation failed: {e}") from None


def _compile_cube_to_bc(cube_path: Path) -> bytes:
    """Compile a .cube job module to .bc, return the bytecode bytes."""
    with tempfile.TemporaryDirectory() as td:
        out_bc = Path(td) / (cube_path.stem + ".bc")
        compile_cube_source(cube_path, out_bc)
        return out_bc.read_bytes()


def _render_template(template_path: Path, **repl: str) -> str:
    s = template_path.read_text(encoding="utf-8")
    for k, v in repl.items():
        s = s.replace(k, v)
    return s


def _compile_template(template_path: Path, **repl: str) -> bytes:
    rendered = _render_template(template_path, **repl)
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td) / "tmp.cube"
        tmp.write_text(rendered, encoding="utf-8")
        return _compile_cube_to_bc(tmp)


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
    sock: Optional[socket.socket]      # None for HTTP-beacon agents
    addr: Tuple[str, int]
    platform: str = "unknown"  # "linux"|"windows"|"unknown"
    bid: str = ""              # stable beacon identity ("ID" line)
    transport: str = "tcp"     # "tcp"|"http"
    last_seen: float = 0.0     # monotonic timestamp of the last beacon/poll
    dead_tcp: bool = False     # TCP socket gone, waiting for a reattach
    jobs: List[Job] = field(default_factory=list)
    out_q: "queue.Queue[str]" = field(default_factory=queue.Queue)
    bin_q: "queue.Queue[str]" = field(default_factory=queue.Queue)  # __BINHEX__ payloads
    lock: threading.Lock = field(default_factory=threading.Lock)
    next_jid: int = 1
    link_parent: Optional[int] = None   # aid of the relaying agent (transport "link")
    link_tag: str = ""                  # "L <tag> " routing tag inside the relay
    # SQLite history capture (server/cube_db.py); managed by process_agent_line
    run_desc: Optional[str] = None
    run_out: List[str] = field(default_factory=list)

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

    def mark_done(self) -> Optional["Job"]:
        """Mark the single running job done and return it (None if the
        agent somehow reported DONE with nothing running). The finished
        Job is returned so callers record the REAL jid: using
        next_jid-1 misattributes history whenever another console queued
        a job while this one was running."""
        with self.lock:
            for j in self.jobs:
                if j.state == "running":
                    j.state = "done"
                    return j
        return None

    def is_done(self, jid: int) -> bool:
        with self.lock:
            return any(j.jid == jid and j.state == "done" for j in self.jobs)


class ServerState:
    def __init__(self, db=None) -> None:
        self.agents: Dict[int, Agent] = {}
        self._aid = 1
        self.lock = threading.Lock()
        # optional SQLite state store (server/cube_db.py) and the open
        # listeners registry (server/cube_listen.py)
        self.db = db
        self.listeners: Dict[int, object] = {}

    def add_agent(self, sock: Optional[socket.socket], addr: Tuple[str, int]) -> Agent:
        with self.lock:
            aid = self._aid
            self._aid += 1
            a = Agent(aid=aid, sock=sock, addr=addr)
            self.agents[aid] = a
            return a

    def beacon_agent(self, bid: str, addr: Tuple[str, int],
                     transport: str = "http") -> Optional[Agent]:
        """Return the persistent agent object for a beacon identity.

        Reattaches to a previous session with the same beacon id (a TCP
        agent switching to HTTP/HTTPS keeps its session id, queued jobs, ...).
        """
        with self.lock:
            for a in self.agents.values():
                if a.bid == bid:
                    a.transport = transport
                    a.sock = None
                    a.dead_tcp = False
                    a.addr = addr
                    return a
            a = Agent(aid=self._aid, sock=None, addr=addr,
                      bid=bid, transport=transport)
            self.agents[self._aid] = a
            self._aid += 1
            return a

    def link_child(self, parent: Agent, tag: str) -> Optional[Agent]:
        """Return the session of a chained agent behind a relay.

        Chained agents speak the normal protocol through their relay: every
        child line arrives prefixed with "L <tag> " and replies are sent
        back with the same prefix (the relay routes them to the child).
        """
        with self.lock:
            for a in self.agents.values():
                if a.link_parent == parent.aid and a.link_tag == tag:
                    a.last_seen = time.monotonic()
                    return a
            a = Agent(aid=self._aid, sock=None, addr=parent.addr,
                      transport="link", link_parent=parent.aid, link_tag=tag)
            self.agents[self._aid] = a
            self._aid += 1
            return a

    def remove_agent(self, aid: int) -> None:
        """Drop an agent; chained agents of a dropped relay go with it."""
        with self.lock:
            self.agents.pop(aid, None)
            for k in [k_ for k_, a_ in self.agents.items()
                      if a_.link_parent == aid]:
                del self.agents[k]

    def rebind_by_bid(self, shell: Agent, bid: str) -> None:
        """A connection just announced beacon id `bid`.

        If a previous session with the same id is waiting to reattach (dead
        TCP socket, migrated to HTTP beacons, or a chained child whose relay
        slot was re-tagged), merge it into `shell`: the session keeps its
        aid, job list and output queues, so the console follows the SAME
        agent across transport switches and reconnects.

        "link" is included: a chained child that reconnects through its
        relay gets a NEW relay tag (one per accepted connection), so without
        this merge every reconnect left an eternal ghost session behind
        (the relay slots lived on while `agents` drowned in dead sessions).
        """
        if not bid:
            return
        with self.lock:
            ghost = None
            for a in self.agents.values():
                if a is not shell and a.bid == bid and (
                        a.transport in ("http", "https", "link") or a.dead_tcp):
                    ghost = a
                    break
            if ghost is None:
                return
            shell.aid = ghost.aid
            shell.jobs = ghost.jobs
            shell.out_q = ghost.out_q
            shell.bin_q = ghost.bin_q
            shell.next_jid = ghost.next_jid
            # drop both registrations, re-register shell under the kept aid
            for aid in [k for k, v in self.agents.items() if v is shell or v is ghost]:
                del self.agents[aid]
            self.agents[shell.aid] = shell

    def get(self, aid: int) -> Optional[Agent]:
        with self.lock:
            return self.agents.get(aid)

    def list_agents(self) -> List[Agent]:
        with self.lock:
            return list(self.agents.values())


def process_agent_line(st: "ServerState", agent: Agent, line: str,
                      sock: Optional[socket.socket],
                      resp: Optional[List[str]] = None,
                      _prefix: str = "") -> None:
    """Handle one agent->server protocol line.

    Replies (NOOP / JOB + bytecode) are written to `sock` when it is given
    (persistent TCP transport), otherwise appended to `resp` (HTTP beacon).
    Replies to a chained agent are prefixed with `_prefix` ("L <tag> "):
    the relaying agent routes them to the right child.
    """
    def emit(data: str) -> None:
        if sock is not None:
            _sendall(sock, (_prefix + data).encode("utf-8"))
        elif resp is not None:
            resp.append(_prefix + data)

    agent.last_seen = time.monotonic()

    if line.startswith("L "):
        # chained-agent line tunneled through a relay: "L <tag> <inner line>"
        rest = line[2:]
        sp = rest.find(" ")
        if sp > 0 and rest.endswith("\n"):
            tag = rest[:sp]
            if len(tag) <= 80:
                child = st.link_child(agent, tag)
                if child is not None:
                    process_agent_line(st, child, rest[sp + 1:],
                                       sock, resp, _prefix=f"L {tag} ")
        return

    if line.startswith("HELLO "):
        agent.platform = line[6:].strip() or "unknown"
        db = getattr(st, "db", None)
        if db is not None:
            db.agent_seen(agent.platform, f"{agent.addr[0]}:{agent.addr[1]}",
                          agent.transport, agent.bid)
        return

    if line.startswith("ID "):
        bid = line[3:].strip()
        st.rebind_by_bid(agent, bid)
        agent.bid = bid
        db = getattr(st, "db", None)
        if db is not None:
            # beacons do not resend HELLO after a server restart: restore
            # the last known platform for this beacon id so the console
            # can keep filtering commands per platform
            if agent.platform in ("unknown", "", None):
                known = db.agent_platform(bid)
                if known:
                    agent.platform = known
            db.agent_seen(agent.platform or "unknown",
                          f"{agent.addr[0]}:{agent.addr[1]}",
                          agent.transport, agent.bid)
        if agent.platform in ("unknown", "", None):
            # beacon ids are baked as "<rand>-<platform>" (cube_agent.cube)
            for plat in ("windows", "linux"):
                if bid.endswith("-" + plat):
                    agent.platform = plat
                    break
        return

    if line == "POLL\n":
        j = agent._pop_next_queued()
        if j is None:
            emit("NOOP\n")
        else:
            # job history capture restarts with each dispatched job
            agent.run_desc = j.desc
            agent.run_out = []
            if j.args:
                # JOB header: args are UTF-8 hex-encoded tokens.
                parts = ["JOB"] + [_hex(a.encode("utf-8")) for a in j.args]
                emit(" ".join(parts) + "\n")
            emit(j.bc_hex)
        return

    if line.startswith("OUT "):
        hex_payload = line[4:].strip()
        try:
            msg = _unhex(hex_payload).decode("utf-8", errors="replace")
        except Exception:
            msg = "[bad OUT payload]"

        # Binary framing (download)
        if msg.startswith("__BINHEX__"):
            agent.bin_q.put(msg[len("__BINHEX__") :].strip())
        else:
            agent.out_q.put(msg)
            # cap the captured job output at 64 KiB per job
            if sum(len(x) for x in agent.run_out) < 65536:
                agent.run_out.append(msg)
        return

    if line == "DONE\n":
        finished = agent.mark_done()
        db = getattr(st, "db", None)
        if db is not None and finished is not None and agent.run_desc is not None:
            db.job_record(agent.aid, finished.jid, agent.run_desc,
                          "done", "".join(agent.run_out))
            agent.run_desc = None
        return

    # unknown lines: ignore


class AgentThread(threading.Thread):
    def __init__(self, st: ServerState, agent: Agent):
        super().__init__(daemon=True)
        self.st = st
        self.agent = agent

    def run(self) -> None:
        sock = self.agent.sock
        assert sock is not None
        rdr = SockReader(sock)
        while True:
            line_b = rdr.readline()
            if line_b is None:
                break
            # SockReader strips the newline; the wire protocol lines keep it
            # ("POLL\n" / "DONE\n" / "L <tag> ...\n" are compared exactly).
            line = line_b.decode("utf-8", errors="replace") + "\n"
            process_agent_line(self.st, self.agent, line, sock)

        try:
            sock.close()
        except OSError:
            pass
        # Sessions with a beacon identity survive a TCP drop: the agent may
        # be switching transport (the console keeps its session this way).
        if self.agent.bid:
            self.agent.dead_tcp = True
        else:
            self.st.remove_agent(self.agent.aid)


def _resolve_module(name: str) -> Optional[Path]:
    """Resolve a module reference for runbc/bgbc.

    Order:
    1. literal path as given (.bc/.cube)
    2. local file with an implied extension (sysinfo -> ./sysinfo.bc)
    3. wrappers/ by stem (sysinfo -> wrappers/sysinfo.bc or .cube)
    4. the control-socket push dir (files uploaded by remote clients)
    """
    p = Path(name)
    if p.exists():
        return p
    for ext in (".bc", ".cube", ".mbc1"):  # .mbc1 = legacy alias
        cand = Path(name + ext)
        if cand.exists():
            return cand
    wdir = REPO_ROOT / "wrappers"
    for ext in (".bc", ".cube", ".mbc1"):  # .mbc1 = legacy alias
        cand = wdir / (p.stem + ext)
        if cand.exists():
            return cand
    if _PUSH_DIR is not None:
        for cand_name in (name, p.stem + ".bc", p.stem + ".cube"):
            cand = _PUSH_DIR / Path(cand_name).name
            if cand.exists():
                return cand
    return None


def _complete_module(text: str) -> List[str]:
    """Complete module references: wrapper stems plus local module files."""
    out: List[str] = []
    has_sep = "/" in text or "\\" in text
    if text and not has_sep:
        wdir = REPO_ROOT / "wrappers"
        if wdir.is_dir():
            for f in sorted(wdir.glob(text + "*")):
                if f.suffix in (".bc", ".cube", ".mbc1"):  # .mbc1 = legacy alias
                    out.append(f.stem)
    if not text or has_sep:
        out.extend(_complete_path(text, exts=(".bc", ".cube", ".mbc1")))
    return sorted(set(out))


class _ThreadOut:
    """Per-thread stdout router.

    Installed as sys.stdout so prints from a control-connection thread (and
    its tail thread) go to the right socket, while the local console and
    server messages keep going to the real stdout.
    """

    def __init__(self, default_out):
        self.default = default_out
        self.local = threading.local()

    def install(self, writer) -> None:
        self.local.writer = writer

    def uninstall(self) -> None:
        self.local.writer = None

    def _w(self):
        return getattr(self.local, "writer", None) or self.default

    def write(self, s: str) -> int:
        return self._w().write(s)

    def flush(self) -> None:
        self._w().flush()

    def isatty(self) -> bool:
        try:
            return self._w().isatty()
        except Exception:
            return False

    def fileno(self) -> int:
        return self.default.fileno()


# The global per-thread stdout router (installed as sys.stdout by serve()).
_THREAD_OUT = _ThreadOut(sys.stdout)

# Control-socket push dir: files uploaded by remote operator clients.
# Initialized by serve(); searched by _resolve_module() so a client-pushed
# module is dispatchable with `runbc <pushed name>`.
_PUSH_DIR: Optional[Path] = None


def set_push_dir(path: Path) -> None:
    global _PUSH_DIR
    _PUSH_DIR = path


def _push_dir() -> Path:
    if _PUSH_DIR is None:
        raise RuntimeError("push dir not initialized (server not started)")
    return _PUSH_DIR


# ---------------------------------------------------------------- packs
# Pack registry: directories indexed by the # META block of each .cube.
# The pack name comes from the META line (or the parent directory when a
# module has none), so a flat directory works as well as pack/<mod>.cube.

_PACKS_FILE = Path.home() / ".cube_packs"
_PACK_DIRS: List[Path] = []
_PACK_INDEX: Dict[Tuple[str, str], dict] = {}


def _load_pack_dirs() -> None:
    if _PACKS_FILE.exists():
        try:
            for line in _PACKS_FILE.read_text().splitlines():
                line = line.strip()
                if line and not line.startswith("#") and Path(line).is_dir():
                    _PACK_DIRS.append(Path(line))
        except OSError:
            pass
    d = REPO_ROOT / "modules"
    if d.is_dir() and d not in _PACK_DIRS:
        _PACK_DIRS.append(d)


def _module_meta(path: Path) -> Optional[dict]:
    """META of a .cube source (or of the .cube sibling of a .bc), if any."""
    if path.suffix.lower() != ".cube":
        cand = path.with_suffix(".cube")
        if not cand.exists():
            return None
        path = cand
    try:
        from cubelib.cube_meta import parse_module_meta, MetaError
        return parse_module_meta(path.read_text(encoding="utf-8"))
    except (OSError, MetaError, UnicodeDecodeError):
        return None


def _pack_of(path: Path) -> str:
    meta = _module_meta(path)
    if meta and meta.get("pack"):
        return meta["pack"].lower()
    # fallback: parent directory name
    return path.parent.name.lower()


def _pack_module_name(path: Path) -> str:
    meta = _module_meta(path)
    if meta:
        return (meta.get("name") or path.stem).lower()
    return path.stem.lower()


def _index_packs(quiet: bool = True) -> None:
    _PACK_INDEX.clear()
    for d in _PACK_DIRS:
        seen: set = set()
        files = sorted(d.rglob("*.cube")) + sorted(d.rglob("*.bc"))
        for f in files:
            if not f.is_file() or f.with_suffix("").suffix == ".preproc":
                continue
            # shared libraries (#import) live in a libs/ subtree - they are
            # includes, not runnable pack modules
            try:
                rel = f.relative_to(d)
            except ValueError:
                rel = f
            if "libs" in rel.parts:
                continue
            # prefer the SOURCE (.cube, with its META); fall back to the .bc
            src = f if f.suffix == ".cube" else f.with_suffix(".cube")
            use = src if src.exists() else f
            if use in seen or use.stem.startswith("home."):
                continue
            seen.add(use)
            key = (_pack_of(use), _pack_module_name(use))
            if key not in _PACK_INDEX:
                plat = "any"
                meta = _module_meta(use)
                if meta and meta.get("platform"):
                    plat = str(meta["platform"]).lower()
                _PACK_INDEX[key] = {"path": use, "platform": plat}

def _pack_dirs() -> List[Path]:
    if not _PACK_DIRS and not _PACK_INDEX:
        _load_pack_dirs()
        _index_packs()
    elif not _PACK_INDEX:
        _index_packs()
    return _PACK_DIRS


def _resolve_pack_module(name: str) -> Optional[Path]:
    """lat.atexec -> registered pack module. Falls back to a single-level
    directory layout `<dir>/<pack>/<module>.cube` even without META."""
    if "." not in name or "/" in name or os.sep in name:
        return None
    _pack_dirs()
    pack, mod = name.split(".", 1)
    pack, mod = pack.lower(), mod.lower()
    entry = _PACK_INDEX.get((pack, mod))
    if entry:
        return entry["path"]
    for d in _PACK_DIRS:
        for ext in (".cube", ".bc"):
            cand = d / pack / (mod + ext)
            if cand.exists():
                return cand
    return None


def packload_dir(root: str, persist: bool = True) -> List[Path]:
    """Register a pack directory (re-indexes the console pack registry)."""
    d = Path(root).expanduser().resolve()
    if not d.is_dir():
        raise FileNotFoundError(d)
    if d not in _PACK_DIRS:
        _PACK_DIRS.append(d)
    if persist:
        try:
            lines = [str(x) for x in _PACK_DIRS]
            _PACKS_FILE.write_text("\n".join(lines) + "\n")
        except OSError:
            pass
    _PACK_INDEX.clear()
    _pack_dirs()
    return sorted({p.parent for p in (e["path"] for e in _PACK_INDEX.values())})


def pack_index() -> Dict[Tuple[str, str], dict]:
    _pack_dirs()
    return _PACK_INDEX


def _complete_pack_module(text: str, platform: Optional[str] = None) -> List[str]:
    """Complete 'pack.module' references, filtered on the agent platform:
    a module whose META platform is neither 'any' nor the agent's is not
    offered (the runbc guard would refuse it anyway). No filter when the
    platform is unknown (None / 'unknown')."""
    _pack_dirs()
    out: List[str] = []
    low = text.lower()
    for (pack, mod), entry in sorted(_PACK_INDEX.items()):
        full = f"{pack}.{mod}"
        if not full.startswith(low):
            continue
        plat = entry.get("platform", "any")
        if platform and platform not in ("unknown", None) \
                and plat not in ("any", platform):
            continue
        out.append(full)
    return out
