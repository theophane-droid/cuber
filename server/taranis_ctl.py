"""Control socket: remote operator consoles (server/client split).

The server can run headless (--headless) and be driven remotely over a TCP
control socket (--ctl PORT). The protocol is line-oriented with the same
commands as the interactive console, plus a few client-facing verbs:

  <any console command>          run it on a per-connection CLI instance,
                                response framed (see below)
  _pushmod <name> <nbytes>      followed by <nbytes> raw bytes: store them in
                                the server push dir; reply "pushed <path>"
  _fetchmod <path>               reply "_BIN <nbytes>" + raw bytes; <path>
                                must live inside the push dir
  _pinfo                        reply with the push dir path
  _comp <beg> <end> <line>      remote TAB completion: reply with the
                                candidate list for the console line

Response framing (SMTP DATA style): every response line starting with "."
is escaped as ".." and every response ends with a lone "." line, so clients
can find the end of a command output.
"""

from __future__ import annotations

import socket
import threading
from pathlib import Path
from typing import Optional

from taranis_core import (_push_dir, _sendall, _THREAD_OUT, ServerState)
from taranis_console import TaranisCLI


class _ConnWriter:
    """File-like object that frames console output onto a control socket."""

    def __init__(self, sock: socket.socket):
        self.sock = sock
        self.buf = ""

    def write(self, s: str) -> int:
        self.buf += s
        while "\n" in self.buf:
            line, self.buf = self.buf.split("\n", 1)
            self.send_line(line)
        return len(s)

    def flush(self) -> None:
        if self.buf:
            line, self.buf = self.buf, ""
            self.send_line(line)

    def send_line(self, line: str) -> None:
        if line.startswith("."):
            line = "." + line
        _sendall(self.sock, (line + "\n").encode("utf-8", "replace"))

    def send_raw(self, data: bytes) -> None:
        _sendall(self.sock, data)

    def terminator(self) -> None:
        _sendall(self.sock, b".\n")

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


def _ctl_push(st: ServerState, rdr: _SockBuf, w: _ConnWriter, arg: str) -> None:
    """Control verb _pushmod: store client-pushed bytes in the push dir."""
    try:
        name, nbytes = arg.split()
        nbytes = int(nbytes)
    except ValueError:
        w.send_line("error: usage: _pushmod <name> <nbytes>")
        w.terminator()
        return
    if nbytes < 0 or nbytes > 64 * 1024 * 1024:
        w.send_line(f"error: bad size {nbytes}")
        w.terminator()
        return
    data = rdr.read(nbytes)
    if len(data) != nbytes:
        w.send_line("error: short read on pushed payload")
        w.terminator()
        return
    safe = Path(name).name  # flattened: no path components accepted
    if not safe or safe in (".", ".."):
        w.send_line(f"error: bad name {name!r}")
        w.terminator()
        return
    dest = _push_dir() / safe
    dest.write_bytes(data)
    w.send_line(f"pushed {dest}")
    w.terminator()


def _ctl_fetch(st: ServerState, rdr: _SockBuf, w: _ConnWriter, arg: str) -> None:
    """Control verb _fetchmod: return a push-dir file as raw bytes."""
    p = Path(arg.strip()).resolve()
    try:
        p.relative_to(_push_dir().resolve())
    except ValueError:
        w.send_line("error: _fetchmod is limited to the server push dir")
        w.terminator()
        return
    if not p.is_file():
        w.send_line(f"error: no such file {arg.strip()}")
        w.terminator()
        return
    data = p.read_bytes()
    w.send_line(f"_BIN {len(data)}")
    w.send_raw(data)
    w.terminator()


def _ctl_complete(cli: TaranisCLI, w: _ConnWriter, arg: str) -> None:
    """Control verb _comp: remote TAB completion.

    Request: `_comp <begidx> <endidx> <raw current console line>`.
    Reply: one candidate per line (server-quoted already; the client may add
    its own local candidates).
    """
    try:
        beg_s, end_s, rawline = arg.split(" ", 2)
        beg, end = int(beg_s), int(end_s)
        rawline = rawline.rstrip("\n")
        if end > len(rawline):
            end = len(rawline)
            beg = min(beg, end)
    except ValueError:
        w.send_line("error: usage: _comp <begidx> <endidx> <line>")
        w.terminator()
        return
    text = rawline[beg:end]
    try:
        head = rawline[:beg]
        if head.strip():
            cmdname = head.split()[0]
            fn = getattr(cli, f"complete_{cmdname}", None)
            if fn is not None:
                candidates = fn(text, rawline, beg, end) or []
            else:
                candidates = cli.completenames(text)
        else:
            candidates = cli.completenames(text)
    except Exception as e:  # completion must never kill the connection
        w.send_line(f"error: completion failed: {e!r}")
        w.terminator()
        return
    for c in candidates[:256]:
        w.send_line(str(c))
    w.terminator()


def _ctl_client(st: ServerState, sock: socket.socket, addr) -> None:
    """One operator connection on the control socket."""
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    print(f"[server] operator console connection from {addr[0]}:{addr[1]}")
    rdr = _SockBuf(sock)
    w = _ConnWriter(sock)
    cli = TaranisCLI(st, interactive=False, writer=w)
    try:
        while True:
            raw = rdr.readline()
            if raw is None:
                break
            line = raw.decode("utf-8", "replace").rstrip("\r")
            verb = line.split()
            if verb and verb[0] == "_pushmod":
                _ctl_push(st, rdr, w, line[len("_pushmod"):].strip())
                continue
            if verb and verb[0] == "_fetchmod":
                _ctl_fetch(st, rdr, w, line[len("_fetchmod"):].strip())
                continue
            if verb and verb[0] == "_pinfo":
                w.send_line(f"pushdir {_push_dir()}")
                w.terminator()
                continue
            if verb and verb[0] == "_comp":
                _ctl_complete(cli, w, line[len("_comp"):].strip())
                continue
            try:
                _THREAD_OUT.install(w)
                stop = cli.onecmd(line)
            except Exception as e:  # operator sees it; the server lives on
                print(f"[ctl] internal error: {e!r}")
            finally:
                w.flush()
                _THREAD_OUT.uninstall()
            w.terminator()
            if stop:
                break
    finally:
        cli._stop_tail()
        try:
            sock.close()
        except OSError:
            pass
        print(f"[server] operator console disconnected ({addr[0]}:{addr[1]})")


def start_control_listener(st: ServerState, host: str, port: int) -> None:
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((host, port))
    srv.listen(16)

    def accept_loop() -> None:
        while True:
            c, addr = srv.accept()
            threading.Thread(target=_ctl_client, args=(st, c, addr),
                             daemon=True).start()

    threading.Thread(target=accept_loop, daemon=True).start()
    print(f"[server] control socket on {host}:{port} "
          f"(connect with: python3 server/taranis_client.py --port {port})")
