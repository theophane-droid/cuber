#!/usr/bin/env python3
"""Cube operator client: remote console for a cube server.

Connects to the server's control socket (--ctl PORT on the server) and gives
the exact same console experience as the local interactive server CLI. The
whole command set lives on the server; this client mostly forwards lines and
prints the framed responses.

Two things are genuinely client-side:
- commands that read a LOCAL file on the operator machine:
  `runbc`/`bgbc` (a local .bc/.cube), `upload` (local source), `cd`-like paths
  not included. The client pushes the file's bytes to the server first
  (_pushmod) and rewrites the command to reference the server-side copy, so
  the server-side runbc/upload workflow, CUBE compilation included, is reused
  as-is.
- `download` writes on the agent -> server push dir first, then the client
  pulls the file back (_fetchmod) and saves it locally.

Run it:
  python3 server/cube_client.py --host 127.0.0.1 --port 9000
  python3 server/cube_client.py -c "agents" -c "use 1" -c "pwd"  # scripted
"""

from __future__ import annotations

import cmd
import os
try:
    import readline  # line editing + history
except ImportError:  # pragma: no cover
    readline = None  # type: ignore
import re
import shlex
import socket
import sys
import time
from pathlib import Path
from typing import List, Optional

HISTORY_FILE = Path.home() / ".cube_history"
ANSI_RE = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
PUSHED_EXTS = (".bc", ".cube", ".mbc1")  # .mbc1 = legacy alias


def _strip_ansi(s: str) -> str:
    return ANSI_RE.sub("", s)


class _SockBuf:
    """Buffered socket reader: lines or exact byte counts."""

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


class CubeClientCmd(cmd.Cmd):
    """The operator-side console: passthrough + local file plumbing."""

    prompt = "cube> "
    intro = ("Cube client - same commands as the server console; "
             "type 'help' for the full list, TAB completes.")

    def __init__(self, host: str, port: int):
        super().__init__()
        self.sock = socket.create_connection((host, port), timeout=10.0)
        self.sock.settimeout(None)
        self.rdr = _SockBuf(self.sock)
        self.color = sys.stdout.isatty() and os.environ.get("NO_COLOR") is None
        # tell the server whether we want ANSI in its responses: without
        # this the server decides by ITS OWN stdout, and a headless server
        # (log redirected) would never emit colors to anyone.
        self.run(f"_color {'on' if self.color else 'off'}", echo=False)
        if self.color:
            self.prompt = "\033[36mcube\033[0m> "
        self._dl_n = 0
        self.push_dir = self._query_push_dir()
        if readline is not None:
            try:
                readline.read_history_file(str(HISTORY_FILE))
            except OSError:
                pass

    # ---- low-level: request/response with framing ----------------------

    def _send_line(self, line: str) -> None:
        self.sock.sendall((line + "\n").encode("utf-8"))

    def _emit(self, line: str) -> None:
        print(line if self.color else _strip_ansi(line))

    def _recv_response(self, echo: bool = True) -> List[str]:
        """Read one framed response: escaped lines until a lone '.'."""
        out: List[str] = []
        while True:
            raw = self.rdr.readline()
            if raw is None:
                raise ConnectionError("server closed the connection")
            ln = raw.decode("utf-8", "replace")
            if ln.startswith(".."):
                ln = ln[1:]
            if ln == ".":
                return out
            if echo:
                self._emit(ln)
            out.append(ln)

    def run(self, line: str, echo: bool = True) -> List[str]:
        """Send one console line, print and return its framed response."""
        self._send_line(line)
        return self._recv_response(echo=echo)

    def remote_complete(self, text: str, line: str, begidx: int,
                        endidx: int) -> List[str]:
        """Ask the server for its TAB candidates on this console line.

        Falls back to an empty list on any error: completion is a convenience,
        never a reason to break the REPL.
        """
        try:
            self._send_line(f"_comp {begidx} {endidx} {line}")
            return [ln for ln in self._recv_response(echo=False)
                    if not ln.startswith("error:")]
        except (ConnectionError, OSError):
            return []

    # ---- completion: local paths + remote candidates -------------------

    def completenames(self, text: str, *_ignored) -> List[str]:
        """Command-name completion: server command list + our local ones.

        The server only offers session commands inside an agent session;
        our local wrappers (runbc, upload, download, ...) follow the same
        gating so the client never proposes what the server would refuse.
        """
        srv = self.remote_complete(text, "", 0, 0)
        srv_set = {n.strip() for n in srv}
        local_always = {"help", "exit", "quit", "eof"}
        names = [n for n in super().completenames(text)
                 if n.strip() in local_always or n.strip() in srv_set]
        for n in srv:
            if n.strip() not in {x.strip() for x in names}:
                names.append(n)
        return names

    def completedefault(self, text: str, line: str, begidx: int,
                        endidx: int) -> List[str]:
        """Any command without a local completer: let the server complete."""
        return self.remote_complete(text, line, begidx, endidx)

    # ---- control verbs --------------------------------------------------

    def _query_push_dir(self) -> Optional[Path]:
        self._send_line("_pinfo")
        for ln in self._recv_response(echo=False):
            if ln.startswith("pushdir "):
                return Path(ln.split(" ", 1)[1].strip())
        return None

    def push_file(self, local: Path) -> Optional[Path]:
        """Push a local file's bytes to the server; return its server path."""
        data = local.read_bytes()
        self._send_line(f"_pushmod {local.name} {len(data)}")
        self.sock.sendall(data)
        for ln in self._recv_response(echo=False):
            if ln.startswith("pushed "):
                return Path(ln.split(" ", 1)[1].strip())
            if ln.startswith("error:"):
                self._emit(ln)
        return None

    def fetch_file(self, server_path: Path) -> Optional[bytes]:
        """Pull raw bytes of a push-dir file from the server."""
        self._send_line(f"_fetchmod {server_path}")
        while True:
            raw = self.rdr.readline()
            if raw is None:
                raise ConnectionError("server closed the connection")
            ln = raw.decode("utf-8", "replace")
            if ln.startswith("_BIN "):
                n = int(ln.split()[1])
                data = self.rdr.read(n)
                # consume the framing terminator so the next request starts
                # on a clean line
                tail = self.rdr.readline()
                if tail is None or tail.strip() not in (b".", b""):
                    raise ConnectionError("bad _fetchmod framing")
                return data
            if ln == ".":
                return None
            if ln.startswith(".."):
                ln = ln[1:]
            if ln.startswith("error:"):
                self._emit(ln)

    # ---- passthrough commands ------------------------------------------

    def emptyline(self) -> bool:
        """Empty line: forward it (the server treats empty lines as a no-op)."""
        self._send_line("")
        self._recv_response()
        return False

    def default(self, line: str) -> None:
        try:
            self.run(line)
        except ConnectionError as e:
            print(f"[client] {e}")
            raise SystemExit(1)

    def do_help(self, arg: str) -> None:
        """help [cmd]

Show the server-side help."""
        self.run(("help " + arg).strip())

    # ---- runbc / bgbc: push local modules first --------------------------

    def _runbc(self, cmdname: str, arg: str) -> None:
        try:
            parts = shlex.split(arg)
        except ValueError as e:
            print(f"parse error: {e}")
            return
        if not parts:
            self.run(f"{cmdname}")
            return
        name = parts[0]
        argv = parts[1:]
        local = Path(name).expanduser()
        if local.exists():
            dest = None
            if local.is_dir():
                print(f"{local} is a directory, not a module")
                return
            dest = self.push_file(local)
            if dest is None:
                print("push failed; module not sent")
                return
            module = str(dest)
        else:
            module = name
        quoted = " ".join(shlex.quote(x) for x in [module] + argv)
        self.run(f"{cmdname} {quoted}")

    def do_runbc(self, arg: str) -> None:
        """runbc <module> [args...]

Run a bytecode/CUBE module on the current agent (local files are pushed)."""
        self._runbc("runbc", arg)

    def do_bgbc(self, arg: str) -> None:
        """bgbc <module> [args...]

Like runbc, in the background (fg <id> to follow)."""
        self._runbc("bgbc", arg)

    def _complete_local_module(self, text: str) -> List[str]:
        out: List[str] = []
        p = Path(text) if text else Path(".")
        d = p.parent if str(p.parent) else Path(".")
        if d.is_dir():
            for f in sorted(d.glob((p.name or "*") + "*")):
                if f.is_file() and (not f.suffix or f.suffix.lower() in PUSHED_EXTS):
                    out.append(str(f))
        return out

    def complete_runbc(self, text: str, line: str, begidx: int, endidx: int) -> List[str]:
        # local module files first, then the server's own candidates
        # (wrapper names, push-dir modules, ...)
        out = self._complete_local_module(text)
        for cand in self.remote_complete(text, line, begidx, endidx):
            if cand.startswith(text) and cand not in out:
                out.append(cand)
        return out

    complete_bgbc = complete_runbc

    # ---- upload / download with local-path awareness ---------------------

    def do_upload(self, arg: str) -> None:
        """upload <local_path> <remote_path>

Upload a file from THIS machine to the agent."""
        try:
            parts = shlex.split(arg)
        except ValueError as e:
            print(f"parse error: {e}")
            return
        if len(parts) != 2:
            self.run("upload")  # server prints usage
            return
        local = Path(parts[0]).expanduser()
        if not local.exists():
            # maybe the file lives on the machine running the server
            self.run(f"upload {shlex.quote(parts[0])} {shlex.quote(parts[1])}")
            return
        dest = self.push_file(local)
        if dest is None:
            print("push failed; upload cancelled")
            return
        self.run(f"upload {shlex.quote(str(dest))} {shlex.quote(parts[1])}")

    def complete_upload(self, text: str, line: str, begidx: int, endidx: int) -> List[str]:
        # token index: everything typed left of the cursor decides which
        # argument is being completed (first = local source).
        words = line[:begidx].split()
        if len(words) <= 1:  # first argument: local path
            return self._complete_local_path(text)
        return []

    def do_download(self, arg: str) -> None:
        """download <remote_path> <local_path>

Download a file from the agent to THIS machine."""
        try:
            parts = shlex.split(arg)
        except ValueError as e:
            print(f"parse error: {e}")
            return
        if len(parts) != 2:
            self.run("download")  # server prints usage
            return
        if self.push_dir is None:
            print("(client: push dir unknown; cannot stage the download)")
            return
        remote, local = parts
        self._dl_n += 1
        staged = self.push_dir / f"dl_{self._dl_n}_{Path(remote).name or 'blob'}"
        lines = self.run(f"download {shlex.quote(remote)} {shlex.quote(str(staged))}")
        if not any("saved" in ln for ln in lines):
            return  # the server already reported the failure
        data = self.fetch_file(staged)
        if data is None:
            print("(client: fetching the staged file from the server failed)")
            return
        dest = Path(local).expanduser()
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
        print(f"[client] saved {len(data)} bytes to {dest}")

    def complete_download(self, text: str, line: str, begidx: int, endidx: int) -> List[str]:
        # second argument: the local destination path
        words = line[:begidx].split()
        if len(words) == 2:  # remote arg done, completing the local one
            return self._complete_local_path(text)
        return []

    def do_bake(self, arg: str) -> None:
        """bake [linux|win] [k=v ...]

Ask the server to generate a preconfigured agent (bytecode or a full
self-contained cuber runner); every produced artifact is fetched back to
this machine automatically."""
        lines = self.run(f"bake {arg}".rstrip())
        for ln in lines:
            if ln.startswith("artifact "):
                parts = ln.split()
                if len(parts) != 3:
                    continue
                server_path, size = Path(parts[1]), parts[2]
                data = self.fetch_file(server_path)
                if data is None:
                    print(f"[client] could not fetch artifact {server_path.name}")
                    continue
                dest = Path(server_path.name)
                dest.write_bytes(data)
                print(f"[client] fetched {dest} ({len(data)} bytes)")

    def complete_bake(self, text: str, line: str, begidx: int, endidx: int) -> List[str]:
        return self.remote_complete(text, line, begidx, endidx)

    def _complete_local_path(self, text: str) -> List[str]:
        out: List[str] = []
        p = Path(text) if text else Path(".")
        d = p.parent if str(p.parent) else Path(".")
        if d.is_dir():
            for f in sorted(d.glob((p.name or "*") + "*")):
                out.append(str(f) + ("/" if f.is_dir() else ""))
        return out

    # ---- session lifecycle -----------------------------------------------

    def do_exit(self, arg: str) -> bool:
        """exit

Disconnect from the server (the server keeps running)."""
        try:
            self.run("exit", echo=False)
        except (ConnectionError, OSError):
            pass
        try:
            self.sock.close()
        except OSError:
            pass
        return True

    do_quit = do_exit

    def do_EOF(self, arg: str) -> bool:
        print()
        return self.do_exit(arg)

    def save_history(self) -> None:
        if readline is None:
            return
        try:
            readline.set_history_length(1000)
            readline.write_history_file(str(HISTORY_FILE))
        except OSError:
            pass


def main() -> int:
    import argparse
    ap = argparse.ArgumentParser(description="Cube operator client")
    ap.add_argument("--host", default="127.0.0.1", help="server host (default: 127.0.0.1)")
    ap.add_argument("-p", "--port", type=int, default=9000,
                    help="server control-socket port (--ctl on the server; default: 9000)")
    ap.add_argument("-c", "--command", action="append", default=None,
                    help="run this command line and exit (repeatable)")
    args = ap.parse_args()

    cli = None
    for attempt in range(10):
        try:
            cli = CubeClientCmd(args.host, args.port)
            break
        except OSError as e:
            if attempt == 9:
                print(f"[client] cannot connect to {args.host}:{args.port}: {e}")
                return 1
            time.sleep(0.5)
    assert cli is not None
    if args.command:
        # Same dispatch path as the interactive loop: runbc/upload/download
        # local-file plumbing must apply in scripted mode too.
        try:
            for cmdline in args.command:
                if cli.onecmd(cmdline):
                    break
        except ConnectionError as e:
            print(f"[client] {e}")
            return 1
        cli.do_exit("")
        return 0
    try:
        cli.cmdloop()
    except KeyboardInterrupt:
        print()
    finally:
        cli.save_history()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
