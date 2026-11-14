#!/usr/bin/env python3
"""Capture real mbc/taranis transcripts for the demo GIFs (v2).

Operator-grade scenarios showing the VM, cross-platform builds, the TLG
language, bytecode and remote hooks. Everything recorded here actually
runs (console + agent over the wire, real binaries). One thing is staged
for the camera: the hostname of the capture machine is renamed to a
fictitious workstation name so no operator accident.

Result: /tmp/gifdemo/v2.json
"""
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path("/home/theo/project/mbc")
OUT = Path("/tmp/gifdemo")
OUT.mkdir(parents=True, exist_ok=True)
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")

# Staged identity for the video (this machine stays anonymous on film):
# hostname is renamed, repo path is shortened, scratch dirs become a
# fictitious lab directory. Only presentation is staged - everything runs.
import re as _re
MUNGE = {
    str(REPO): "~mbc",
    "sauron01": "WS-FORENSIC-07",
    " theo theo ": " operator operator ",
}
_WORKDIR_RX = _re.compile(r"/tmp/(gifdemo/[a-z0-9_]+|demo2[a-z]?_[a-z0-9_]+)")


def cam(s: str) -> str:
    s = s.replace("\r", "")
    for a, b in MUNGE.items():
        s = s.replace(a, b)
    s = _WORKDIR_RX.sub("/labs/target", s)
    return s


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def compile_agent(tmp_dir, port, name="a.tlg", link=""):
    src = (REPO / "agents" / "taranis_agent.tlg").read_text()
    src = src.replace('config.set("C2", "PORT", "9001")',
                      'config.set("C2", "PORT", "%d")' % port)
    if link:
        src = src.replace('config.set("C2", "LNKP", "")',
                          'config.set("C2", "LNKP", "%d")' % link)
    tlg = Path(tmp_dir) / name
    tlg.write_text(src)
    bc = Path(tmp_dir) / (name + ".bc")
    r = subprocess.run([sys.executable, str(REPO / "tools" / "taranis_lang.py"),
                        str(tlg), "-o", str(bc), "--globals-base", "128"],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    return bc


class Console:
    """Server + agent over the wire; records a demo scenario."""

    def __init__(self, env=None, workdir=None):
        self.tmp = Path(tempfile.mkdtemp(prefix="demo2_"))
        self.port = free_port()
        self.bc = compile_agent(self.tmp, self.port)
        self.logpath = self.tmp / "s.log"
        self.srv = subprocess.Popen(
            [sys.executable, "-u", str(REPO / "server" / "taranis_server.py"),
             "--port", str(self.port),
             "--db", str(self.tmp / "state.db")],
            stdin=subprocess.PIPE, stdout=open(self.logpath, "wb"),
            stderr=subprocess.STDOUT)
        e = dict(os.environ)
        e["BCVM_ALLOW_FFI"] = "1"
        if env:
            e.update(env)
        wd = workdir or self.tmp
        self.ag = subprocess.Popen(
            [str(REPO / "build" / "mbc"), "-n", str(self.bc)],
            stdout=open(self.tmp / "a.log", "wb"), stderr=subprocess.STDOUT,
            cwd=wd, env=e)
        self.events = []
        self.mark_pos = 0
        for _ in range(60):
            time.sleep(0.4)
            self._send("agents")
            if b"platform=" in self._read():
                break
        time.sleep(0.6)
        self._send("use 1")
        time.sleep(1.0)
        self.mark_pos = len(self._read())

    def _read(self):
        return self.logpath.read_bytes()

    def _send(self, line):
        self.srv.stdin.write((line + "\n").encode())
        self.srv.stdin.flush()

    def cmd(self, line, wait=2.5, maxlines=16, prompt="taranis(1·linux)> "):
        self.mark_pos = len(self._read())
        self._send(line)
        time.sleep(wait)
        raw = self._read()[self.mark_pos:].decode(errors="replace")
        self.events.append({"e": "cmd", "t": cam(line), "prompt": prompt})
        n = 0
        for ln in raw.splitlines():
            ln = cam(ANSI.sub("", ln).rstrip())
            s = ln.strip()
            if not s or re.match(r"^taranis.*>", s) or s == line.strip():
                continue
            self.events.append({"e": "out", "t": ln})
            n += 1
            if n >= maxlines:
                break

    def done(self):
        self.ag.kill()
        self.srv.kill()
        return self.events


CLEAN_PATH = "/tmp/cmbin:" + os.environ["PATH"]


def shell(cmd, cwd=None, env=None, maxlines=16):
    e = dict(os.environ)
    e["BCVM_ALLOW_FFI"] = "1"
    e["LD_LIBRARY_PATH"] = ""   # vscode's libstdc++ breaks cmake otherwise
    e["PATH"] = CLEAN_PATH
    if env:
        e.update(env)
    r = subprocess.run(cmd, shell=True, cwd=cwd or str(REPO),
                       capture_output=True, text=True, env=e)
    return [ANSI.sub("", cam(ln)).rstrip()
            for ln in r.stdout.splitlines() if ln.strip()][:maxlines]


def make_wrappers():
    """Small clean-named wrappers so the on-film commands are the real ones."""
    b = OUT / "bin"
    b.mkdir(exist_ok=True)
    (b / "taranis-lang").write_text(
        "#!/bin/sh\nexec python3 %s/tools/taranis_lang.py \"$@\"\n" % REPO)
    (b / "bcdis").write_text(
        "#!/bin/sh\nexec python3 %s/tools/bcdis.py \"$@\"\n" % REPO)
    (b / "mbc").write_text(
        "#!/bin/sh\nexec %s/build/mbc \"$@\"\n" % REPO)
    for f in b.iterdir():
        f.chmod(0o755)
    return str(b)


def shell_scenario(name, title, steps):
    ev = []
    for cmd, kw in steps:
        lines = shell(cmd, cwd=kw.get("cwd"), env=kw.get("env"),
                      maxlines=kw.get("maxlines", 14))
        ev.append({"e": "cmd", "t": cam(cmd), "prompt": "$ "})
        for ln in lines:
            ev.append({"e": "out", "t": ln})
    return {"name": name, "title": title, "events": ev}


def main():
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("only", nargs="*")
    args = ap.parse_args()
    only = set(args.only)
    txpath = OUT / "v2.json"
    txn = json.loads(txpath.read_text()) if txpath.exists() else {}


    # ---------- D1: build once, run anywhere ----------
    d = OUT / "d1_deploy"
    if not d.exists():
        shutil.copytree(REPO, d, ignore=shutil.ignore_patterns(
            "build", "build_*", ".git", "site", "__pycache__"))
        (d / "build-win64").mkdir(exist_ok=True)
        shutil.copy(REPO / "build-win64" / "mbc.exe", d / "build-win64" / "mbc.exe")
    if not (d / "build_demo" / "mbc").exists():
        shell("cmake -S . -B build_demo -DCMAKE_BUILD_TYPE=Release >/dev/null "
              "&& cmake --build build_demo -j4 >/dev/null 2>&1",
              cwd=str(d))
    txn["deploy"] = shell_scenario("deploy", "Build once, run anywhere", [
        ("ls -l build_demo/mbc", {"cwd": str(d)}),
        ("file build_demo/mbc build-win64/mbc.exe | cut -c1-72",
         {"cwd": str(d), "maxlines": 2}),
        ("python3 tools/taranis_lang.py agents/taranis_agent.tlg -o beacon.bc --globals-base 128",
         {"cwd": str(d)}),
        ("ls -l beacon.bc", {"cwd": str(d)}),
    ])

    # ---------- D2: TLG -> bytecode ----------
    pw2 = OUT / "pipeline_work"
    pw2.mkdir(exist_ok=True)
    # ---------- FFI live on a connected agent ----------
    c = Console()
    c.cmd("runbc demos/payloads/sysinfo_ffi.tlg", 6.0, maxlines=10)
    c.cmd("vm ffi", 3.0, maxlines=6)
    c.cmd("vm stat", 3.0, maxlines=3)
    txn["ffi"] = {"name": "ffi", "title": "Dynamic FFI from a job, on the agent",
                  "events": c.done()}

    # ---------- D3: operator console ----------
    pw = OUT / "d3_workdir"
    pw.mkdir(exist_ok=True)
    (pw / "app.log").write_text(
        "login OK user=alice\nlogin DENIED user=bob reason=badpass\n"
        "upload OK user=alice\nlogin DENIED user=root reason=locked\n")
    c = Console(workdir=pw)
    c.cmd("agents", 2.5, prompt="taranis> ")
    c.cmd("use 1", 1.5, prompt="taranis> ", maxlines=2)
    c.cmd("pwd", 2.5)
    c.cmd("ls", 3.0, maxlines=5)
    c.cmd("cat app.log", 3.0, maxlines=6)
    c.cmd("modules", 6.0, maxlines=10)
    txn["console"] = {"name": "console", "title": "Operator console",
                      "events": c.done()}

    # ---------- D4: C2 profiles at runtime ----------
    c = Console()
    c.cmd("c2 show", 3.0, maxlines=8)
    c.cmd("c2 set poll 2000", 2.5, maxlines=2)
    c.cmd("c2 set jitter 500", 2.5, maxlines=2)
    c.cmd("c2 show", 3.0, maxlines=8)
    c.cmd("ad", 5.0, maxlines=12)
    txn["c2ops"] = {"name": "c2ops", "title": "Reconfigure the C2 at runtime",
                    "events": c.done()}

    # ---------- D5: cross-platform bytecode ----------
    txn["crossplat"] = shell_scenario(
        "crossplat", "Same bytecode, Linux and Windows", [
            ("./build/mbc examples/arith.bc", {"maxlines": 2}),
            ("wine build-win64/mbc.exe examples/arith.bc", {"maxlines": 2}),
            ("ls -l build-win64/mbc.exe", {"maxlines": 2}),
        ])

    # ---------- D6: hooks live on the beacon ----------
    c = Console()
    c.cmd("vm hooks", 3.0, maxlines=3)
    c.cmd("runbc demos/payloads/sleep_hook_persist.tlg", 13.0, maxlines=11)
    c.cmd("vm hooks", 3.0, maxlines=3)
    c.cmd("runbc demos/payloads/sleep_trigger.tlg", 9.0, maxlines=7)
    c.cmd("vm hooks", 3.0, maxlines=3)
    c.cmd("vm stat", 3.0, maxlines=3)
    txn["hooks"] = {"name": "hooks", "title": "Hook the beacon's Sleep, from a job",
                    "events": c.done()}

    # ---------- D7: recon over FFI ----------
    c = Console()
    c.cmd("dns example.com a", 4.5, maxlines=4)
    c.cmd("ldap dc=corp,dc=purple host=127.0.0.1:3890 "
          "bind=cn=admin,dc=corp,dc=purple pass=admin123", 8.0, maxlines=11)
    c.cmd("dns _kerberos._tcp.corp.purple srv", 4.5, maxlines=4)
    txn["recon"] = {"name": "recon", "title": "DNS + LDAP through raw FFI",
                    "events": c.done()}

    # ---------- D8: the VM does not die ----------
    c = Console()
    (REPO / "demos" / "payloads" / "crash.tlg").write_text(
        "def main():\n    z = 0\n    print(10 / z)\n    return 0\n")
    c.cmd("vm stat", 3.0, maxlines=3)
    shutil.copy(REPO / "demos" / "payloads" / "sleep_hook_persist.tlg", pw / "unrelated.tlg")
    c.cmd("runbc demos/payloads/crash.tlg", 5.0, maxlines=4)
    c.cmd("vm stat", 3.0, maxlines=3)
    c.cmd("pwd", 3.0, maxlines=2)
    c.cmd("vm mem", 3.0, maxlines=3)
    txn["robust"] = {"name": "robust", "title": "A crashing job never kills the beacon",
                     "events": c.done()}

    # ---------- D9: chaining ----------
    tmp = Path(tempfile.mkdtemp(prefix="demo2c_"))
    port = free_port()
    link_port = free_port()
    srv = subprocess.Popen(
        [sys.executable, "-u", str(REPO / "server" / "taranis_server.py"),
         "--port", str(port), "--db", str(tmp / "state.db")],
        stdin=subprocess.PIPE,
        stdout=open(tmp / "s.log", "wb"), stderr=subprocess.STDOUT)
    relay_bc = compile_agent(tmp, port, "relay.tlg", link=link_port)
    child_src = (REPO / "agents" / "taranis_agent.tlg").read_text()
    child_src = child_src.replace('config.set("C2", "PORT", "9001")',
                                  'config.set("C2", "PORT", "%d")' % link_port)
    (tmp / "child.tlg").write_text(child_src)
    cbc = tmp / "child.tlg.bc"
    subprocess.run([sys.executable, str(REPO / "tools" / "taranis_lang.py"),
                    str(tmp / "child.tlg"), "-o", str(cbc),
                    "--globals-base", "128"], check=True, capture_output=True)
    envf = dict(os.environ); envf["BCVM_ALLOW_FFI"] = "1"
    target_dir = OUT / "d9_target"
    target_dir.mkdir(exist_ok=True)
    relay = subprocess.Popen([str(REPO / "build" / "mbc"), "-n", relay_bc],
                             stdout=open(tmp / "relay.log", "wb"),
                             stderr=subprocess.STDOUT, env=envf,
                             cwd=str(target_dir))
    time.sleep(1.2)
    child = subprocess.Popen([str(REPO / "build" / "mbc"), "-n", cbc],
                             stdout=open(tmp / "child.log", "wb"),
                             stderr=subprocess.STDOUT, env=envf,
                             cwd=str(target_dir))
    ev = []
    lp = tmp / "s.log"

    def send(line):
        srv.stdin.write((line + "\n").encode())
        srv.stdin.flush()

    t0 = time.time()
    while time.time() - t0 < 30:
        time.sleep(0.5)
        send("agents")
        time.sleep(0.8)
        if b"transport=link" in lp.read_bytes():
            break

    def snap(cmd, prompt, wait, maxlines=12):
        pos = len(lp.read_bytes())
        send(cmd)
        time.sleep(wait)
        ev.append({"e": "cmd", "t": cam(cmd), "prompt": prompt})
        n = 0
        for ln in lp.read_bytes()[pos:].decode(errors="replace").splitlines():
            ln = cam(ANSI.sub("", ln).rstrip())
            s = ln.strip()
            if not s or re.match(r"^taranis.*>", s) or s == cmd.strip():
                continue
            ev.append({"e": "out", "t": ln})
            n += 1
            if n >= maxlines:
                break

    snap("agents", "taranis> ", 2.5, maxlines=4)
    snap("use 2", "taranis> ", 1.5, maxlines=2)
    snap("hostname", "taranis(2·linux)> ", 4.0, maxlines=4)
    snap("pwd", "taranis(2·linux)> ", 3.0, maxlines=3)
    child.kill(); relay.kill(); srv.kill()
    txn["chain"] = {"name": "chain", "title": "Chain agents behind one exit",
                    "events": ev}

    drop = set()
    if only:
        for k in list(txn):
            if k not in only:
                drop.add(k)
        txn = {k: v for k, v in txn.items() if k in only}
    txpath.write_text(json.dumps(txn, indent=1))
    print("captured", len(txn), "scenarios", "(filtered)" if only else "")
    for k, v in txn.items():
        print("  %-10s events=%d" % (k, len(v["events"])))


if __name__ == "__main__":
    main()
