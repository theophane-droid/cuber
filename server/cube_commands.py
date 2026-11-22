"""Operator infrastructure commands for the Cube console.

Mixin for CubeCLI (server/cube_console.py): deployment-side commands
that work whether the console is local or a remote control connection.

  listen [open tcp|http|https <port> [host] [cert=<p> key=<p>]]
         [close <port>]         dynamic listeners, persisted in the state db
  bake [linux|win] [k=v ...]     generate a preconfigured agent: bytecode
                                 or a full self-contained cuber binary
                                 (cross-compiled for Windows)
  db                             state database status

bake options (key=value):
  host=... port=... transport=tcp|http|https poll=<ms> jitter=<ms>
  link_port=<p> link_host=<h>    C2 profile baked into the agent defaults
  format=bc|exe                  bc = agent bytecode only (fast),
                                 exe = self-contained cuber with the agent
                                 embedded (cmake build; win cross-compiles)

Every produced artifact is written under the server push dir and echoed as
`artifact <server path> <size>`; the operator client fetches them so the
binaries land on the operator machine.
"""

from __future__ import annotations

import os
import subprocess
import sys
import time
from pathlib import Path
from typing import Dict, Optional

from cube_core import REPO_ROOT, compile_cube_source, _push_dir

# tools/bake_c2.py holds the single C2-profile rewrite rule (embed_build.sh
# uses it as a CLI too); import it in-process instead of re-implementing.
_TOOLS_DIR = str(REPO_ROOT / "tools")
if _TOOLS_DIR not in sys.path:
    sys.path.insert(0, _TOOLS_DIR)
import bake_c2  # noqa: E402

_BAKE_KEYS = {
    "host": "HOST", "port": "PORT", "transport": "TRAN",
    "poll": "POLL", "jitter": "JITR",
    "link_port": "LNKP", "link_host": "LNKH",
}



class OperatorCommandsMixin:
    """listen / bake / db commands."""

    # ---- listeners -----------------------------------------------------

    def do_listen(self, arg: str) -> None:
        """listen [open <tcp|http|https> <port> [host] [cert=<pem> key=<pem>]]
                  [close <port>]

Open, close and list listeners at runtime (no port needs to be chosen when
the server starts). Open listeners are persisted and reopened on restart."""
        from cube_listen import open_listener, close_listener, list_listeners
        parts = arg.split()
        st = self.st
        if not parts:
            lis = list_listeners(st)
            if not lis:
                print("(no listeners open; see: listen open tcp 9001)")
                return
            for l in lis:
                print(f"  {l.transport:6s} {l.host}:{l.port}"
                      f"{'  ' + l.params if l.params else ''}")
            return
        if parts[0] == "open":
            if len(parts) < 3:
                print("usage: listen open <tcp|http|https> <port> [host] "
                      "[cert=<pem> key=<pem>]")
                return
            kind = parts[1].lower()
            host = parts[3] if len(parts) > 3 else "0.0.0.0"
            m = dict(kv.split("=", 1) for kv in parts[4:] if "=" in kv)
            try:
                port = int(parts[2])
            except ValueError:
                print(f"bad port: {parts[2]}")
                return
            ok, msg = open_listener(st, kind, host, port,
                                    cert=m.get("cert"), key=m.get("key"))
            print(msg)
            return
        if parts[0] == "close":
            if len(parts) != 2:
                print("usage: listen close <port>")
                return
            try:
                port = int(parts[1])
            except ValueError:
                print(f"bad port: {parts[1]}")
                return
            ok, msg = close_listener(st, port)
            print(msg)
            return
        print("usage: listen | listen open <kind> <port> ... | listen close <port>")

    def complete_listen(self, text: str, line: str, begidx: int, endidx: int):
        words = line[:begidx].split()
        opts = []
        if len(words) == 1:
            opts = ["open", "close"]
        elif len(words) == 2 and words[1] == "open":
            opts = ["tcp", "http", "https"]
        if text:
            return [o for o in opts if o.startswith(text)]
        return opts

    # ---- bake -----------------------------------------------------------

    def do_bake(self, arg: str) -> None:
        """bake [linux|win] [k=v ...]

Generate a preconfigured agent. Without host=/port=/transport=, bake picks
an OPEN LISTENER: the one listener currently open is baked in by default
(multiple listeners are listed and `bake listener=<port>` chooses one;
no listener open is treated the same way as no host). Options:
host, port, transport, poll, jitter, link_port, link_host, listener,
format (bc = bytecode only, exe = self-contained cuber runner)."""
        from cube_listen import list_listeners
        parts = arg.split()
        platform = "linux"
        opts: Dict[str, str] = {}
        for p in parts:
            if "=" in p:
                k, v = p.split("=", 1)
                opts[k] = v
            elif p in ("linux", "lin", "win", "win64", "windows"):
                platform = p
        if platform in ("win", "win64", "windows"):
            platform = "win"

        # Which listener do we bake against? In priority order:
        #   1. explicit listener=<port>
        #   2. explicit host=/port=/transport= (possibly partial)
        #   3. the single listener currently open (the common case)
        #   4. nobody knows -> show how to choose and stop
        lis = list_listeners(self.st)
        chosen = None
        if "listener" in opts:
            want = str(opts.pop("listener"))
            for l in lis:
                if str(l.port) == want:
                    chosen = l
            if chosen is None:
                print(f"no open listener on port {want}; open listeners:")
                for l in lis:
                    print(f"  {l.transport:6s} {l.host}:{l.port}")
                return
        if chosen is None and not ({"host", "port", "transport"} & opts.keys()):
            if len(lis) == 1:
                chosen = lis[0]
                print(f"[bake] baking the open listener in: "
                      f"{chosen.transport} {chosen.host}:{chosen.port}")
            elif not lis:
                print("no listener open - bake needs to know where the agent")
                print("should reach you. Open one first:")
                print("  listen open tcp 9001                  # then: bake")
                print("or bake against a listener that is not on this server:")
                print("  bake host=10.0.0.5 port=9001 transport=tcp")
                return
            else:
                print("several listeners open - choose one to bake in:")
                for l in lis:
                    print(f"  {l.transport:6s} {l.host}:{l.port}"
                          f"    bake listener={l.port}")
                return
        if chosen is not None:
            host = chosen.host
            if host in ("", "0.0.0.0", "::"):
                host = "127.0.0.1"
                print(f"[bake] listener binds all interfaces; baking "
                      f"host=127.0.0.1 (pass host=<reachable-ip> to override)")
            opts.setdefault("host", host)
            opts.setdefault("port", str(chosen.port))
            opts.setdefault("transport", chosen.transport)
        fmt = opts.get("format", "exe")

        # C2 profile -> agent source
        src = (REPO_ROOT / "agents" / "cube_agent.cube").read_text(encoding="utf-8")
        try:
            for opt, key in _BAKE_KEYS.items():
                if opt in opts:
                    src = bake_c2.bake_key(src, key, opts[opt], first_only=True)
        except ValueError as e:
            print(f"bake: {e}")
            return

        out_dir = _push_dir()
        tag = time.strftime("%Y%m%d-%H%M%S")
        bc_out = out_dir / f"cube-agent-{platform}-{tag}.bc"
        try:
            compile_cube_source(_write_bake_source(src, out_dir), bc_out,
                               proc_id_base=300, helper_base=65000,
                               globals_base=128)
        except RuntimeError as e:
            print(f"bake: {e}")
            return
        print(f"[bake] agent bytecode: {bc_out} ({bc_out.stat().st_size} bytes)")
        print(f"artifact {bc_out} {bc_out.stat().st_size}")
        if fmt == "bc":
            return
        if fmt != "exe":
            print(f"bake: unknown format {fmt!r} (bc | exe)")
            return

        # self-contained binary: the embed_build.sh flow (cmake + embedded
        # payload); we hand it our already-baked agent source
        exe_name = f"cuber-agent-{platform}-{tag}" + (".exe" if platform == "win" else "")
        exe_out = out_dir / exe_name
        baked_src = out_dir / "cube_agent_baked.cube"
        cmd = ["bash", str(REPO_ROOT / "tools" / "embed_build.sh"),
               "--bc", str(baked_src),
               # the agent is a host program: its own globals must live at
               # 128+ so server-dispatched job modules (globals 0-127) can
               # never overwrite the agent's state (docs/agent.md)
               "--globals-base", "128",
               "--out", str(exe_out)]
        if platform == "win":
            cmd += ["--toolchain", str(REPO_ROOT / "cmake" / "toolchains"
                                       / "mingw-w64-x86_64.cmake")]
        # HTTPS-capable runner: CUBE_BAKE_CURL=1 adds -DBCVM_ENABLE_CURL=ON
        # (plus any extra -D defs from CUBE_BAKE_CURL_DEFS="A=B;C=D", e.g.
        # CURL_LIBRARY/CURL_INCLUDE_DIR for a cross/static curl SDK).
        if os.environ.get("CUBE_BAKE_CURL", "").lower() in ("1", "yes", "on", "true"):
            cmd += ["-D", "BCVM_ENABLE_CURL=ON"]
            for d in os.environ.get("CUBE_BAKE_CURL_DEFS", "").split(";"):
                if d.strip():
                    cmd += ["-D", d.strip()]
        print("[bake] building the runner with the embedded agent "
              f"(platform={platform}, release build; this can take a minute)")
        env = {k: v for k, v in os.environ.items() if k not in ("LD_LIBRARY_PATH",)}
        try:
            r = subprocess.run(cmd, cwd=str(REPO_ROOT), capture_output=True,
                               text=True, env=env, timeout=600)
        except FileNotFoundError:
            print("bake: embed_build.sh not runnable (bash or cmake missing)")
            return
        if r.returncode != 0 or not exe_out.is_file():
            print("[bake] build failed:")
            print("\n".join((r.stdout + r.stderr).strip().splitlines()[-6:]))
            return
        print(f"[bake] runner: {exe_out} ({exe_out.stat().st_size} bytes)")
        print("[bake] run it with no arguments - the baked agent starts itself")
        print(f"artifact {exe_out} {exe_out.stat().st_size}")

    def complete_bake(self, text: str, line: str, begidx: int, endidx: int):
        from cube_listen import list_listeners
        words = line[:begidx].split()
        if text.startswith("transport="):
            return [t for t in ("transport=tcp", "transport=http",
                                "transport=https") if t.startswith(text)]
        if text.startswith("format="):
            return [t for t in ("format=bc", "format=exe") if t.startswith(text)]
        lis_opts = []
        try:
            lis_opts = [f"listener={l.port}" for l in list_listeners(self.st)]
        except Exception:
            pass
        opts = ["linux", "win", "host=", "port=", "transport=", "poll=",
                "jitter=", "link_port=", "link_host=", "format=", *lis_opts]
        if text:
            return [o for o in opts if o.startswith(text)]
        return opts

    # ---- state db --------------------------------------------------------

    def do_db(self, arg: str) -> None:
        """db

State database status (path and row counts). See cube_db.py for the
schema; query it with any sqlite3 client."""
        db = getattr(self.st, "db", None)
        if db is None or not db.enabled:
            print("state db: disabled")
            return
        s = db.stats()
        print(f"state db: {db.path} "
              f"(agents={s.get('agents', 0)} jobs={s.get('jobs', 0)} "
              f"events={s.get('events', 0)})")


def _write_bake_source(src: str, out_dir: Path) -> Path:
    """Persist a baked agent source next to its artifacts (for the record)."""
    p = out_dir / "cube_agent_baked.cube"
    p.write_text(src, encoding="utf-8")
    return p
