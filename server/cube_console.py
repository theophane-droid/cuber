"""The Cube operator console (cmd.Cmd).

One instance per console: the local interactive loop, or one per
control-socket connection (headless mode). Shares ServerState with the
rest of the server.
"""

from __future__ import annotations

import cmd
import queue
import shlex
import time
import threading
from difflib import get_close_matches
from pathlib import Path
from typing import List, Optional

try:
    import readline  # line editing + history for the console
except ImportError:  # pragma: no cover - Windows without readline builds
    readline = None  # type: ignore

from cube_core import REPO_ROOT, ServerState, Agent
from cube_core import (C, _compile_cube_to_bc, _compile_template,
                          _complete_module, _complete_path, _complete_pack_module,
                          _resolve_module, _THREAD_OUT, _module_meta,
                          _resolve_pack_module, packload_dir, pack_index)
from cube_commands import OperatorCommandsMixin
from cube_agentcmds import AgentCommandsMixin

class CubeCLI(OperatorCommandsMixin, AgentCommandsMixin, cmd.Cmd):
    """The operator console.

    Conveniences:
    - readline line editing + persistent history (~/.cube_history)
    - bare module names resolve against wrappers/ (runbc sysinfo)
    - `last` re-runs the previous dispatching command (empty line is a no-op)
    - unknown commands get a "did you mean" hint
    """

    intro = ("Cube operator console - type 'help' (or '?') for commands;\n"
             "TAB completes, history persists, 'last' re-runs the last command.")

    HISTORY_FILE = Path.home() / ".cube_history"
    # Commands that never count as "last dispatch" nor repeat on empty line.
    # Pure navigation/status commands never become the "last" dispatch.
    _NAV = {"exit", "quit", "eof", "last", "use", "back", "agents", "jobs",
            "fg", "?", "help", ""}

    # Context split: the main menu only shows infrastructure commands;
    # agent-session commands are listed (and TAB-completed) once an agent
    # session is entered with `use`. They stay callable everywhere: outside
    # a session they fail cleanly with a "use: use <id>" hint.
    _MAIN_CMDS = ("agents", "use", "listen", "bake", "db", "install",
                  "last")
    _AGENT_CMDS = ("back", "jobs", "fg", "runbc", "bgbc",
                   "ps", "whoami", "env", "hostname",
                   "pwd", "id", "uptime", "netstat", "modules", "vm",
                   "cat", "grep", "ls", "cd", "upload", "download",
                   "dns", "ad", "ldap", "c2", "sleep", "fs")
    _AGENT_CMDS_SET = frozenset(_AGENT_CMDS)

    # Agent-session commands backed by a per-platform template under
    # agents/builtins/<plat>/: a command is only offered (TAB, help) when
    # its template exists for the CURRENT agent's platform - e.g. 'ldap'
    # and 'modules' have no Windows twin, so they are not proposed on a
    # Windows agent. Commands absent from this table (session/job plumbing
    # and cross-platform wrappers like ps/whoami/env/hostname) are always
    # offered inside a session.
    _AGENT_CMD_TPL = {
        "pwd": "pwd", "c2": "c2get", "cat": "cat", "id": "id",
        "uptime": "uptime", "netstat": "netstat", "grep": "grep",
        "dns": "dns", "ad": "ad", "ldap": "ldap", "vm": "vm",
        "modules": "modules", "cd": "cd", "ls": "ls",
        "upload": "upload", "download": "download", "fs": "fs_on",
    }

    def _agent_cmds_for(self, platform: Optional[str]) -> List[str]:
        """Agent commands available on the given agent platform: a
        template-backed command is offered when its .cube exists in the
        platform dir (agents/builtins/linux|win) OR in the shared all/
        dir (runs on both - VM-only or runtime-branched)."""
        plat_dir = {"linux": "linux", "windows": "win"}.get(platform or "",
                                                            "linux")
        base = REPO_ROOT / "agents" / "builtins"
        out: List[str] = []
        for n in self._AGENT_CMDS:
            tpl = self._AGENT_CMD_TPL.get(n)
            if tpl is not None and not (base / plat_dir / f"{tpl}.cube").exists() \
                    and not (base / "all" / f"{tpl}.cube").exists():
                continue
            out.append(n)
        return out

    def __init__(self, st: ServerState, interactive: bool = True,
                 writer: Optional["_ConnWriter"] = None):
        super().__init__()
        self.st = st
        self.interactive = interactive
        # Output routing for remote (control-socket) consoles:
        # when set, _THREAD_OUT installs this writer for our tail thread so
        # streamed agent output goes to the right client connection.
        self._writer = writer
        self.cur_agent: Optional[int] = None
        self._last_cmd: Optional[str] = None
        self._tail_stop = threading.Event()
        self._tail_thread = threading.Thread(target=self._tail_loop, daemon=True)
        self._tail_thread.start()
        if self.interactive:
            self._load_history()

    def _stop_tail(self) -> None:
        self._tail_stop.set()
        if self._tail_thread.is_alive() and self._tail_thread is not threading.current_thread():
            self._tail_thread.join(timeout=1.0)

    # ---- terminal / readline plumbing --------------------------------

    def _load_history(self) -> None:
        if readline is None:
            return
        try:
            readline.read_history_file(str(self.HISTORY_FILE))
        except OSError:
            pass

    def _save_history(self) -> None:
        if readline is None or not self.interactive:
            return
        try:
            readline.set_history_length(1000)
            readline.write_history_file(str(self.HISTORY_FILE))
        except OSError:
            pass

    @property
    def prompt(self) -> str:
        if self.cur_agent is None:
            return f"{C.CYAN}cube{C.RESET}> "
        a = self.st.get(self.cur_agent)
        plat = a.platform if a else "?"
        return (f"{C.CYAN}cube{C.RESET}"
                f"({C.GREEN}{self.cur_agent}·{plat}{C.RESET})> ")

    def precmd(self, line: str) -> str:
        cmdname = line.strip().split()[0].lower() if line.strip() else ""
        if cmdname not in self._NAV:
            self._last_cmd = line.strip()
        return line

    def onecmd(self, line: str) -> object:
        """Track dispatches here too: over the control socket, commands run
        through onecmd() directly and cmd.Cmd never calls precmd()."""
        cmdname = line.strip().split()[0].lower() if line.strip() else ""
        if cmdname not in self._NAV:
            self._last_cmd = line.strip()
        return super().onecmd(line)

    def emptyline(self) -> bool:
        """An empty line does nothing (`last` re-runs the previous command)."""
        return False

    def default(self, line: str) -> None:
        first = line.strip().split()[0] if line.strip() else ""
        candidates = [n[3:] for n in dir(self) if n.startswith("do_")]
        hits = get_close_matches(first, candidates, n=2, cutoff=0.6)
        hint = f" (did you mean: {' / '.join(hits)}?)" if hits else ""
        print(f"{C.RED}unknown command: {first}{C.RESET}{hint}")
        print("type 'help' or '?' for the command list")

    # ---- contextual help (main menu vs agent session) ------------------

    def _cmd_hint(self, name: str) -> str:
        doc = getattr(self, "do_" + name, None)
        if doc is None or not doc.__doc__:
            return ""
        lines = [ln.strip() for ln in doc.__doc__.strip().splitlines() if ln.strip()]
        # the first docstring line is the usage; when it only repeats the
        # command name (no arguments), show the description instead
        if lines and lines[0] == name and len(lines) > 1:
            return lines[1]
        return lines[0] if lines else ""

    def _help_table(self, title: str, names) -> None:
        print(f"{C.BOLD}{title}{C.RESET}")
        for n in names:
            fn = getattr(self, "do_" + n, None)
            if fn is None:
                continue
            hint = self._cmd_hint(n)
            print(f"  {n:<10s} {hint}")
        print()

    def do_help(self, arg: str) -> None:
        """help [command | module]

- no argument: the console commands for the current context (main menu
  or agent session; inside a session only the commands available on
  the agent's platform are listed)
- a command name: its full reference
- a module (path, wrapper name or pack.module): its META block
  (usage, arguments, platform)."""
        arg = arg.strip()
        if arg and not hasattr(self, f"do_{arg.split()[0]}"):
            # module help: wrappers name, path, or pack.module
            resolved = _resolve_module(arg) or (
                _resolve_pack_module(arg) if "." in arg else None)
            if resolved is not None:
                from cubelib.cube_meta import render_help
                meta = _module_meta(resolved)
                if meta:
                    meta.setdefault(
                        "name", arg if "." not in arg else arg.split(".", 1)[1])
                    print(render_help(meta, meta["name"]))
                else:
                    print(f"{resolved} has no META block "
                          "(document it with '# META key: value' comments)")
                return
            print(f"{C.RED}no help for: {arg}{C.RESET}")
            return
        if arg:
            super().do_help(arg)
            return
        self._help_table("server commands (main menu)", self._MAIN_CMDS)
        if self.cur_agent is None:
            agents = self.st.list_agents()
            if agents:
                print(f"{C.DIM}agents online: pick one with 'use <id>' "
                      f"(or 'use' alone) to unlock its session commands{C.RESET}")
            else:
                print(f"{C.DIM}no agent connected yet - bake/deploy one ('bake' "
                      f"lists open listeners by default), then 'use <id>'{C.RESET}")
            print(f"{C.DIM}full command set is only listed inside a session; "
                  f"'help <command>' works anywhere{C.RESET}")
        else:
            a = self.st.get(self.cur_agent)
            avail = self._agent_cmds_for(a.platform if a else None)
            self._help_table("agent session commands", avail)
            hidden = len(self._AGENT_CMDS) - len(avail)
            if hidden and a and a.platform not in ("unknown", None):
                print(f"{C.DIM}({hidden} command(s) hidden: not available "
                      f"on platform '{a.platform}'){C.RESET}")
        print("  back       leave the session")
        print("  exit       quit the client")
        print(f"{C.DIM}TAB completes; 'help <command>' shows one command's "
              f"full reference{C.RESET}")

    # TAB completion follows the same context split: agent commands are
    # only offered, and only listed, inside a session - and only those
    # that exist for the current agent's platform.
    def completenames(self, text: str, *ignored) -> List[str]:
        names = super().completenames(text, *ignored)
        if self.cur_agent is None:
            names = [n for n in names if n.strip() not in self._AGENT_CMDS_SET]
        else:
            a = self.st.get(self.cur_agent)
            avail = set(self._agent_cmds_for(a.platform if a else None))
            names = [n for n in names
                     if n.strip() not in self._AGENT_CMDS_SET
                     or n.strip() in avail]
        return names


    def _tail_loop(self) -> None:
        # Prints agent outputs opportunistically without blocking the CLI.
        if self._writer is not None:
            _THREAD_OUT.install(self._writer)
        while not self._tail_stop.is_set():
            time.sleep(0.05)
            a = self.st.get(self.cur_agent) if self.cur_agent else None
            if not a:
                continue
            try:
                msg = a.out_q.get_nowait()
            except queue.Empty:
                continue
            print(msg, end="")

    # ---- top-level navigation -----------------------------------------

    def _agents_table(self) -> None:
        agents = self.st.list_agents()
        if not agents:
            print(f"{C.DIM}(no agents connected){C.RESET}")
            return
        for a in agents:
            mark = f"{C.GREEN}*{C.RESET}" if a.aid == self.cur_agent else " "
            extra = ""
            if a.transport in ("http", "https"):
                idle = time.monotonic() - a.last_seen if a.last_seen else -1
                idle_s = f"{idle:.0f}s" if idle >= 0 else "-"
                extra = f"  transport={a.transport} (seen {idle_s} ago)"
            elif a.transport == "link":
                parent = self.st.get(a.link_parent) if a.link_parent else None
                via = parent.aid if parent else "?"
                extra = f"  transport=link (via relay {via})"
            elif a.dead_tcp:
                extra = f"  {C.DIM}transport=tcp (closed, may reattach){C.RESET}"
            print(f"{mark} {C.BOLD}{a.aid}{C.RESET}  {a.addr[0]}:{a.addr[1]}"
                  f"  platform={a.platform}{extra}  jobs={len(a.jobs)}")

    def do_agents(self, arg: str) -> None:
        """agents

List connected agents (the current session is marked with *)."""
        self._agents_table()

    def do_use(self, arg: str) -> None:
        """use [agent_id]

Enter an agent session. Without an id, selects the first connected agent."""
        arg = arg.strip()
        if not arg:
            agents = self.st.list_agents()
            if not agents:
                print("no agent connected yet")
                return
            aid = agents[0].aid
        else:
            try:
                aid = int(arg)
            except ValueError:
                print("usage: use [agent_id]")
                return
        if not self.st.get(aid):
            print("unknown agent; run 'agents' to list ids")
            return
        self.cur_agent = aid

    def do_back(self, arg: str) -> None:
        """back

Leave current agent session."""
        self.cur_agent = None

    def do_exit(self, arg: str) -> bool:
        """exit

Quit the server CLI."""
        self._save_history()
        return True

    do_quit = do_exit

    def do_EOF(self, arg: str) -> bool:
        """EOF (Ctrl-D)

Exit the CLI cleanly instead of looping on end of input."""
        print()
        return self.do_exit(arg)

    def complete_use(self, text: str, line: str, begidx: int, endidx: int) -> List[str]:
        ids = [str(a.aid) for a in self.st.list_agents()]
        return [i for i in ids if i.startswith(text)]

    # ---- agent session helpers -----------------------------------------

    def _require_agent(self) -> Optional[Agent]:
        if self.cur_agent is None:
            print("not in an agent session; use: use <id>  (or 'use' alone)")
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

    # ---- jobs -----------------------------------------------------------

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
                color = {"done": C.GREEN, "running": C.YELLOW}.get(j.state, C.DIM)
                print(f"[{j.jid}] {color}{j.state:7s}{C.RESET}  {j.desc}")

    def do_fg(self, arg: str) -> None:
        """fg <job_id>

Stream agent output until the specified job is done."""
        a = self._require_agent()
        if not a:
            return
        try:
            jid = int(arg.strip())
        except ValueError:
            print("usage: fg <job_id>")
            return
        t0 = time.time()
        while True:
            try:
                msg = a.out_q.get(timeout=0.1)
                print(msg, end="")
            except queue.Empty:
                pass
            if a.is_done(jid):
                # Drain whatever is still queued: the tail thread races us
                # for out_q lines and may hold back part of the output.
                while True:
                    try:
                        msg = a.out_q.get_nowait()
                    except queue.Empty:
                        break
                    print(msg, end="")
                took = time.time() - t0
                print(f"{C.DIM}[job {jid} done in {took:.1f}s]{C.RESET}")
                return
            cur = self.st.get(a.aid)
            if cur is None or (cur.dead_tcp and cur.transport == "tcp"):
                # agent dropped mid-follow: stop instead of hanging forever
                # (the session is kept: an agent that just switched transport
                # reattaches with its beacon id and can be followed again)
                print(f"{C.RED}[agent disconnected while following job {jid}]{C.RESET}")
                return
            if time.time() - t0 > 120.0:
                print(f"{C.RED}[job {jid} still running after 120s; giving up on fg]"
                      f"{C.RESET} (keep polling with: fg {jid})")
                return

    # ---- bytecode execution ----------------------------------------------

    def _send_module(self, foreground: bool, arg: str) -> None:
        a = self._require_agent()
        if not a:
            return
        parts = shlex.split(arg)
        if not parts:
            print("usage: runbc <module> [args...]")
            print("  <module> is a .bc/.cube file or a wrappers/ name")
            return
        force = parts[0].startswith("!")
        if force:
            parts[0] = parts[0][1:]
        name = parts[0]
        argv = parts[1:]
        resolved = _resolve_module(name)
        if resolved is None and "." in name:
            resolved = _resolve_pack_module(name)
        if resolved is not None and not force:
            meta = _module_meta(resolved)
            if meta:
                want = meta.get("platform", "any")
                if want != "any" and a.platform not in ("unknown", None) \
                        and want != a.platform:
                    print(f"{C.RED}platform mismatch: {name} targets "
                          f"'{want}', agent runs '{a.platform}' "
                          f"(prefix the module with ! to force){C.RESET}")
                    return
        if resolved is None:
            print(f"{C.RED}module not found: {name}{C.RESET}")
            wrappers = sorted(p.stem for p in (REPO_ROOT / "wrappers").glob("*.bc"))
            if wrappers:
                print(f"{C.DIM}available wrappers: {' '.join(wrappers)}{C.RESET}")
            return
        path = resolved
        try:
            if path.suffix.lower() in (".cube", ".mbc1"):  # .mbc1 = legacy alias
                blob = _compile_cube_to_bc(path)
            else:
                blob = path.read_bytes()
        except Exception as e:
            print(f"{C.RED}{e}{C.RESET}")
            return
        desc = f"{name} {' '.join(argv)}".strip()
        jid = a.enqueue_bc(blob, desc, args=argv)
        if foreground:
            print(f"{C.DIM}[-> agent] job [{jid}] {desc}{C.RESET}")
            self.do_fg(str(jid))
        else:
            print(f"[queued] job [{jid}] {desc} (follow with: fg {jid})")

    def do_install(self, arg: str) -> None:
        """install <git-url | path> [--name <dir>]

Install a module plugin (the cuber-modules layout: lib/ + modules/)
and load it IMMEDIATELY: the pack index is refreshed, every
pack.module is callable (runbc) and TAB-complete. A git URL is cloned
(--depth 1) into ~/.cube_modules/<name> (re-pulled when already
present); a local path is registered in place. Persisted across
console sessions in ~/.cube_packs."""
        import subprocess
        parts = shlex.split(arg)
        if not parts:
            print("usage: install <git-url | path> [--name <dir>]")
            return
        src = parts[0]
        name = ""
        if "--name" in parts:
            i = parts.index("--name")
            if i + 1 < len(parts):
                name = parts[i + 1]
        if "://" in src or src.startswith("git@") or src.endswith(".git"):
            if not name:
                name = src.rstrip("/").split("/")[-1]
                if name.endswith(".git"):
                    name = name[:-4]
            dst = Path.home() / ".cube_modules" / name
            if dst.exists():
                print(f"[install] already cloned, pulling: {dst}")
                r = subprocess.run(["git", "-C", str(dst), "pull", "--ff-only"],
                                  capture_output=True, text=True, timeout=120)
            else:
                print(f"[install] cloning {src} -> {dst}")
                r = subprocess.run(["git", "clone", "--depth", "1", src, str(dst)],
                                   capture_output=True, text=True, timeout=300)
            if r.returncode != 0:
                print(f"{C.RED}git failed: {r.stderr.strip()[:300]}{C.RESET}")
                return
            root = dst
        else:
            root = Path(src).expanduser()
            if not root.is_dir():
                print(f"{C.RED}not a directory: {src}{C.RESET}")
                return
            root = root.resolve()
        mods = root / "modules" if (root / "modules").is_dir() else root
        idx_before = len(pack_index())
        try:
            packload_dir(str(mods), persist=True)
        except FileNotFoundError:
            print(f"{C.RED}no modules under {mods}{C.RESET}")
            return
        idx = pack_index()
        mods_by_pack: dict = {}
        for (p, m) in idx:
            mods_by_pack.setdefault(p, []).append(m)
        print(f"[install] {len(idx) - idx_before} new, {len(idx)} modules "
              f"loaded from {mods}")
        for p in sorted(mods_by_pack):
            print(f"  {p} ({len(mods_by_pack[p])}): "
                  + " ".join(sorted(mods_by_pack[p])))

    def do_packload(self, arg: str) -> None:
        """packload <dir> [--nopersist]

Register a directory of pack modules (indexed from each module's # META
block: pack + name). Persisted across console sessions in ~/.cube_packs."""
        parts = shlex.split(arg)
        if not parts:
            print("usage: packload <dir> [--nopersist]")
            return
        try:
            dirs = packload_dir(parts[0], persist="--nopersist" not in parts)
        except FileNotFoundError:
            print(f"directory not found: {parts[0]}")
            return
        idx = pack_index()
        mods = [f"{p}.{m}" for (p, m) in sorted(idx)]
        print(f"[packs] {len(mods)} modules in {len(dirs)} dirs "
              f"({', '.join(str(d) for d in dirs)})")
        mods_line = "  ".join(mods)
        print(f"{C.DIM}{mods_line[:4000]}{C.RESET}")

    def do_packs(self, arg: str) -> None:
        """packs [name]

List loaded pack modules (name.resolved via META), or the modules of one
pack with their descriptions and platforms."""
        idx = pack_index()
        if not idx:
            print("no pack loaded; use: packload <dir>")
            return
        if arg:
            pack = arg.strip().lower()
            for (p, m), e in sorted(idx.items()):
                if p == pack:
                    meta = _module_meta(e["path"]) or {}
                    desc = meta.get("desc", "")
                    plat = meta.get("platform", "any")
                    req = [a for a in meta.get("args", []) if a["required"]]
                    s = f"{p}.{m:16s} [{plat}] {desc}"
                    if req:
                        s += "  (required: " + ",".join(a["name"] for a in req) + ")"
                    print(s)
            return
        by: dict = {}
        for (p, m) in idx:
            by.setdefault(p, []).append(m)
        for p in sorted(by):
            print(f"{p} ({len(by[p])}): " + " ".join(sorted(by[p])))

    def do_runbc(self, arg: str) -> None:
        """runbc <module> [args...]

Send a bytecode module to the agent and follow its output.
<module> is a .bc/.cube file path or a bare wrappers/ name
(e.g. 'runbc sysinfo' or 'runbc fs_list /etc')."""
        self._send_module(foreground=True, arg=arg)

    def do_bgbc(self, arg: str) -> None:
        """bgbc <module> [args...]

Same as runbc, but queues the job in the background (fg <id> to follow)."""
        self._send_module(foreground=False, arg=arg)

    def do_last(self, arg: str) -> None:
        """last

Re-run the previous dispatching command (runbc, builtins, ...) verbatim."""
        if not self._last_cmd:
            print("nothing to re-run yet")
            return
        print(f"{C.DIM}[re-run] {self._last_cmd}{C.RESET}")
        self.onecmd(self._last_cmd)

    def complete_runbc(self, text: str, line: str, begidx: int,
                        endidx: int) -> List[str]:
        out = _complete_module(text)
        # pack.module candidates, filtered on the current agent platform
        a = self.st.get(self.cur_agent) if self.cur_agent else None
        for cand in _complete_pack_module(text, a.platform if a else None):
            if cand not in out:
                out.append(cand)
        return out

    complete_bgbc = complete_runbc

    def complete_packload(self, text, line, begidx, endidx):
        return _complete_path(text)

