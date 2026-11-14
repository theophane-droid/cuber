#!/usr/bin/env python3
"""Capture real mbc/taramis transcripts for demo GIF rendering.

Each scenario runs the actual binaries (console + agent via pipes, or direct
shell runs) and records a list of events:
  {"e": "cmd", "t": "..."}   -> line typed at a prompt
  {"e": "out", "t": "..."}   -> line of captured output
with the prompt label stored once per scenario.
Result: transcripts.json
"""
import json
import re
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


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def compile_agent(tmp, port, name="a.tlg", link=""):
    src = (REPO / "agents" / "taramis_agent.tlg").read_text()
    src = src.replace('config.set("C2", "PORT", "9001")', f'config.set("C2", "PORT", "{port}")')
    if link:
        src = src.replace('config.set("C2", "LNKP", "")', f'config.set("C2", "LNKP", "{link}")')
    tlg = tmp / name
    tlg.write_text(src)
    bc = tmp / (name + ".bc")
    r = subprocess.run(
        [sys.executable, str(REPO / "tools" / "taramis_lang.py"), str(tlg),
         "-o", str(bc), "--globals-base", "128"],
        capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    return bc


class Console:
    """Server + one agent harness; records typed commands and their output."""

    def __init__(self, prompt="taramis> ", use_line="use 1"):
        self.tmp = Path(tempfile.mkdtemp(prefix="gifcap_"))
        self.port = free_port()
        self.bc = compile_agent(self.tmp, self.port)
        self.logpath = self.tmp / "s.log"
        self.log = open(self.logpath, "wb")
        self.srv = subprocess.Popen(
            [sys.executable, "-u", str(REPO / "server" / "taramis_server.py"),
             "--port", str(self.port)],
            stdin=subprocess.PIPE, stdout=self.log, stderr=subprocess.STDOUT)
        self.aout = open(self.tmp / "a.log", "wb")
        self.ag = subprocess.Popen(
            [str(REPO / "build" / "mbc"), "-n", str(self.bc)],
            stdout=self.aout, stderr=subprocess.STDOUT, cwd=self.tmp)
        self.events = []
        self.eval = 0
        self.prompt = prompt
        # wait for the agent registration
        for _ in range(60):
            time.sleep(0.25)
            self._send("agents")
            if b"platform=" in self.readlog():
                break
        time.sleep(0.3)
        if use_line:
            self._send(use_line)
            time.sleep(0.3)
        # swallow everything so far
        self.mark()

    def readlog(self):
        with open(self.logpath, "rb") as f:
            return f.read()

    def _send(self, line):
        self.srv.stdin.write((line + "\n").encode())
        self.srv.stdin.flush()

    def mark(self):
        self.eval = len(self.readlog())

    def run(self, cmd, wait=2.0, maxlines=14, keep=True):
        """Type cmd at the console, capture output lines."""
        self.mark()
        self._send(cmd)
        time.sleep(wait)
        raw = self.readlog()[self.eval:].decode(errors="replace")
        lines = [ANSI.sub("", ln).rstrip() for ln in raw.splitlines()]
        # drop echoed cmd-only artifact: first line may be "[job N] cmd" or echo
        trimmed = [ln for ln in lines if ln.strip()]
        out = []
        for ln in trimmed:
            if not keep and re.match(r"^taramis.*>\s*$", ln.strip()):
                continue
            out.append(ln)
        # cut trailing prompt + following
        final = []
        for i, ln in enumerate(out):
            if re.match(r"^taramis.*>", ln.strip()):
                break
            final.append(ln)
        out = final[:maxlines]
        self.events.append({"e": "cmd", "t": cmd, "prompt": self.prompt})
        for ln in out:
            if ln.strip() == cmd.strip():
                continue
            if re.match(r"^\[-> agent\] job", ln) or re.match(r"^\[job \d+\]", ln.strip()):
                continue
            self.events.append({"e": "out", "t": ln})
        self.mark()

    def done(self):
        self.ag.kill()
        self.srv.kill()
        self.log.close()
        self.aout.close()
        return self.events


def shell(cmd, cwd=None, env=None):
    """Run a real shell command, return output lines."""
    import os
    e = dict(os.environ)
    if env:
        e.update(env)
    r = subprocess.run(cmd, shell=True, cwd=cwd or str(REPO), capture_output=True,
                       text=True, env=e)
    return [ANSI.sub("", ln).rstrip() for ln in r.stdout.splitlines()]


def shell_scenario(name, title, prompt, steps, outpath=None):
    """steps: [(cmd, kwargs_for_shell)]"""
    ev = []
    for cmd, kw in steps:
        lines = shell(cmd, cwd=kw.get("cwd"), env=kw.get("env"))
        lines = [ln for ln in lines if ln.strip()][: kw.get("maxlines", 16)]
        ev.append({"e": "cmd", "t": cmd, "prompt": prompt})
        for ln in lines:
            ev.append({"e": "out", "t": ln})
    return {"name": name, "title": title, "events": ev}


def main():
    txn = {}

    # 1 - quickstart: compile and run
    qdir = OUT / "quickstart_workdir"
    qdir.mkdir(exist_ok=True)
    txn["quickstart"] = shell_scenario(
        "quickstart", "Compile and run bytecode", "$ ", [
            ("python3 tools/taramis_lang.py examples/lang_v1_hello.mbc1 -o hello.bc", {} ),
            ("ls -l hello.bc", {}),
            ("./build/mbc hello.bc", {}),
        ])

    # 2 - console basics
    c = Console()
    c.prompt = "taramis> "
    c.run("agents", 2.5)
    c.prompt = "taramis(1·linux)> "
    c.run("pwd", 2.5)
    c.run("ls", 3.0)
    c.run("jobs", 2.0, maxlines=6)
    txn["console"] = {"name": "console", "title": "Operator console", "events": c.done()}

    # 3 - zero-fork builtins
    c = Console()
    c.prompt = "taramis(1·linux)> "
    c.run("id", 2.5)
    c.run("uptime", 2.5)
    c.run("netstat", 3.5, maxlines=6)
    c.run("runbc whoami", 3.0, maxlines=4)
    txn["zerofork"] = {"name": "zerofork", "title": "Zero-fork builtins", "events": c.done()}

    # 4 - C2 profiles
    c = Console()
    c.prompt = "taramis(1·linux)> "
    c.run("c2 show", 3.0, maxlines=8)
    c.run("c2 set poll 1000", 2.5, maxlines=3)
    c.run("c2 set jitter 250", 2.5, maxlines=3)
    c.run("c2 show", 3.0, maxlines=8)
    txn["c2"] = {"name": "c2", "title": "C2 profiles at runtime", "events": c.done()}

    # 5 - introspection
    c = Console()
    c.prompt = "taramis(1·linux)> "
    c.run("vm stat", 2.5)
    c.run("vm cfg", 3.0, maxlines=11)
    txn["vm"] = {"name": "vm", "title": "Live VM introspection", "events": c.done()}

    # 6 - AD/recon (dns + ldap on the test OpenLDAP)
    c = Console()
    c.prompt = "taramis(1·linux)> "
    c.run("dns example.com a", 4.5, maxlines=4)
    c.run("ldap dc=corp,dc=purple host=127.0.0.1:3890 bind=cn=admin,dc=corp,dc=purple pass=admin123",
          8.0, maxlines=13)
    txn["recon"] = {"name": "recon", "title": "AD / LDAP recon over FFI", "events": c.done()}

    # 7 - upload/download
    updir = Path(tempfile.mkdtemp(prefix="gifup_"))
    (updir / "loot.txt").write_text("credential stub for the purple demo\n" * 4)
    c = Console()
    c.prompt = "taramis(1·linux)> "
    c.run(f"upload {updir}/loot.txt loot.txt", 5.0, maxlines=4)
    c.run("cat loot.txt", 2.5, maxlines=3)
    dn = updir / "back.txt"
    c.run(f"download loot.txt {dn}", 5.0, maxlines=4)
    got = dn.exists()
    extra = [f"{dn}  ({dn.stat().st_size if got else 0} bytes)"]
    ev = c.done()
    ev.append({"e": "cmd", "t": f"ls -l {dn}", "prompt": "$ "})
    if got:
        ev.append({"e": "out", "t": f"-rw-r--r-- 1 theo theo {dn.stat().st_size} loot back.txt"})
    txn["transfer"] = {"name": "transfer", "title": "Upload / download over the beacon",
                       "events": ev}

    # 8 - agent chaining (relay + child) - no capture of commands, synthesize
    #     prompts around the read slices
    tmp = Path(tempfile.mkdtemp(prefix="gifchain_"))
    port = free_port()
    link_port = free_port()
    srvlog = open(tmp / "s.log", "wb")
    srv = subprocess.Popen(
        [sys.executable, "-u", str(REPO / "server" / "taramis_server.py"),
         "--port", str(port)],
        stdin=subprocess.PIPE, stdout=srvlog, stderr=subprocess.STDOUT)
    relay_bc = compile_agent(tmp, port, "relay.tlg", link=link_port)
    child_bc = None
    src = (REPO / "agents" / "taramis_agent.tlg").read_text()
    src = src.replace('config.set("C2", "PORT", "9001")', f'config.set("C2", "PORT", "{link_port}")')
    (tmp / "child.tlg").write_text(src)
    cbc = tmp / "child.tlg.bc"
    subprocess.run([sys.executable, str(REPO / "tools" / "taramis_lang.py"),
                    str(tmp / "child.tlg"), "-o", str(cbc), "--globals-base", "128"],
                   check=True, capture_output=True)
    lo = open(tmp / "relay.log", "wb")
    relay = subprocess.Popen([str(REPO / "build" / "mbc"), "-n", relay_bc],
                             stdout=lo, stderr=subprocess.STDOUT)
    time.sleep(1.2)
    co = open(tmp / "child.log", "wb")
    child = subprocess.Popen([str(REPO / "build" / "mbc"), "-n", cbc],
                             stdout=co, stderr=subprocess.STDOUT)
    ev = []
    last_mark = [0]

    def send(line):
        srv.stdin.write((line + "\n").encode())
        srv.stdin.flush()

    def spawn_and_record(cmd, prompt, wait, maxlines=14, wants="[a-z]"):
        """Send cmd, sleep, then record the lines produced since last call."""
        time.sleep(0.2)
        last_mark[0] = len(Path(tmp, "s.log").read_bytes())
        send(cmd)
        time.sleep(wait)
        raw = Path(tmp, "s.log").read_bytes()[last_mark[0]:].decode(errors="replace")
        ev.append({"e": "cmd", "t": cmd, "prompt": prompt})
        n = 0
        for ln in raw.splitlines():
            ln = ANSI.sub("", ln).rstrip()
            s = ln.strip()
            if not s or re.match(r"^taramis.*>$", s):
                continue
            if s == cmd.strip():
                continue
            if "use 2" in cmd and re.match(r"^\[.*agent.*\]", s):
                continue
            ev.append({"e": "out", "t": ln})
            n += 1
            if n >= maxlines:
                break

    # wait until the chained agent is registered, silently
    t0 = time.time()
    while time.time() - t0 < 30:
        time.sleep(0.4)
        last_mark[0] = len(Path(tmp, "s.log").read_bytes())
        send("agents")
        time.sleep(1.0)
        if "transport=link" in Path(tmp, "s.log").read_bytes()[last_mark[0]:].decode(errors="replace"):
            break
    # one clean "agents" capture
    spawn_and_record("agents", "taramis> ", 2.5, maxlines=4)
    spawn_and_record("use 2", "taramis> ", 1.5, maxlines=3)
    spawn_and_record("hostname", "taramis(2\u00b7linux)> ", 4.0, maxlines=6)
    spawn_and_record("pwd", "taramis(2\u00b7linux)> ", 3.0, maxlines=6)
    child.kill(); relay.kill(); srv.kill()
    srvlog.close(); lo.close(); co.close()
    txn["chain"] = {"name": "chain", "title": "Agent chaining through one exit", "events": ev}

    # 9 - sleep-obfuscation hook (linux, standalone)
    txn["sleep_hook"] = shell_scenario(
        "sleep_hook", "Sleep-encrypt hook (Ekko-style)", "$ ", [
            ("BCVM_ALLOW_FFI=1 ./build/mbc examples/lang_v1_hook_sleep_encrypt.bc",
             {"env": {"BCVM_ALLOW_FFI": "1"}, "maxlines": 12}),
        ])

    # 10 - windows hook + cross-compiled size (wine)
    txn["win_hook"] = shell_scenario(
        "win_hook", "Cross-compiled Windows agent, CreateRemoteThread hook", "$ ", [
            ("ls -l build-win64/mbc.exe build_small/mbc", {"maxlines": 3}),
            ("BCVM_ALLOW_FFI=1 wine build-win64/mbc.exe examples/lang_v1_hook_createremotethread.bc",
             {"env": {"BCVM_ALLOW_FFI": "1"}, "maxlines": 13}),
        ])

    (OUT / "transcripts.json").write_text(json.dumps(txn, indent=1))
    print("captured:", len(txn))
    for k, v in txn.items():
        print(f"  {k:12s} events={len(v['events'])}")


if __name__ == "__main__":
    main()
