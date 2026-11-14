<p align="center">
  <img src="docs/logo.png" alt="MBC logo" width="512">
</p>

# MBC: a bytecode implant you actually want to operate

MBC is a tiny bytecode VM for adversary-emulation and purple-team work.
Drop one binary on a box, and from that point on you barely touch the
machine again: everything the operator does afterwards (recon, module
runs, tooling, cleanup) is bytecode, sent over the wire and executed by
the VM.

The rest of this page is demonstrations, because that is what the tool is:
everything below is a real run (console + agent over the wire, actual
binaries, real timings). Only the identity of the demo machine is staged:
the hostname on screen is a prop, nothing else is scripted.

## Why bother with a bytecode implant

A BOF is compiled C staged into the beacon at runtime: the loader
**allocates memory, writes the object sections, flips the pages to RX/RWX
and jumps** to the entry through a function pointer. That is the
shellcode gesture, rehearsed on every single capability push, and it is
exactly what defenders are best at catching: RWX transitions, execution
in unbacked memory, import patching by an in-memory loader. MBC removes
the gesture entirely: bytecode is **data**, not native code, and the
"loader" is the interpreter inside the on-disk binary.

| | classic BOF (compiled C) | MBC (bytecode + VM) |
|---|---|---|
| staging | alloc, write, RX/RWX flip, jump into fresh memory | bytecode arrives as data and stays in RW heap pages; nothing new ever becomes executable |
| transfer of execution | call through a function pointer into unbacked memory | the VM's instruction pointer walks the interpreter loop; nothing is jumped to |
| native calls | resolved and patched by the in-memory loader, then called flat | symbols resolved by name via the OS loader (`dlopen`/`LoadLibrary`), called through a guarded C wrapper |
| changing behavior | new artifact, same load pattern, every time | `runbc` another job; the binary on the box never moves and does the same thing |
| replay & audit | rerun approximate source, trust the build | replay the exact bytecode bytes that ran on the wire |

The last row is the purple bargain: the bytecode *is* the evidence,
byte for byte on both camps' captures; EDR testing happens by varying
the payload, not the pattern. No exploits, no credential theft, no
built-in evasion, a programmable engagement runtime. What you run on it
is yours to justify.

## Demonstrations

### Build once, run anywhere <a id="deploy"></a>

![](demos/demo-deploy.gif)

The whole engine in one C11 codebase: the Linux binary is ~70 KB, the
Windows build (cross-compiled straight from Linux with MinGW) is ~78 KB,
and the agent (its own bytecode) is under 10 KB. Capabilities are
removable bytecode modules, never compiled in.

### The operator console <a id="console"></a>

![](demos/demo-console.gif)

The console is where an engagement happens: agents register, you pick one,
and from there every interaction is a job with streamed output (`last`
re-runs the previous job). The `modules` command shows what the beacon
process actually has loaded; directory listing, file reads and the recon
builtins fork nothing. The server keeps the console listeners and the
agents; you can run it headless (`--headless --ctl 9000`) and work from
your own machine with `python3 server/taranis_client.py --port 9000`,
same commands, local files pushed to the server for you.

### Dynamic FFI, from a job, on the connected agent <a id="ffi"></a>

![](demos/demo-ffi.gif)

The payload below is a whole job, sent to the live agent with `runbc`:
it resolves `uname` and `sysconf` **by name** at runtime, calls them, and
decodes the real `struct utsname` (6×`char[65]`) out of a pinned memory
buffer. Two symbols, one C struct, zero compilation on the target:

```python
def main():
    f_uname = ffi.import_("libc.so.6", "uname")
    f_sysconf = ffi.import_("libc.so.6", "sysconf")

    buf = mem.new(390)                 # struct utsname on the VM heap
    rc = ffi.call(f_uname, mem.ptr(buf))
    if rc != 0:
        print("ffi: uname rc =", rc)
        return 1

    b = mem.read(buf, 0, 390)          # char[65] fields at fixed offsets
    print("sysname  :", enc.cstrz_to_str(bytes.slice(b, 0, 65)))
    print("nodename :", enc.cstrz_to_str(bytes.slice(b, 65, 65)))
    print("release  :", enc.cstrz_to_str(bytes.slice(b, 130, 65)))
    print("version  :", enc.cstrz_to_str(bytes.slice(b, 195, 65)))
    print("machine  :", enc.cstrz_to_str(bytes.slice(b, 260, 65)))

    print("cpus     :", ffi.call(f_sysconf, 84))  # _SC_NPROCESSORS_ONLN
    return 0
```

That is the whole trick of MBC: any C library on the box is an API the
agent can decide to call at runtime, `vm ffi` lists what is resolved,
and every call runs under the fault guard (a bad signature is an error
value, not a dead beacon).

### Same bytecode on Linux and Windows <a id="crossplat"></a>

![](demos/demo-crossplat.gif)

One bytecode file, two runtimes: the Linux build and the cross-compiled
Windows `mbc.exe` (here under Wine) produce the same result. The
cross-build is warning-clean and part of the regression suite.

### Repoint the beacon at runtime <a id="c2ops"></a>

![](demos/demo-c2ops.gif)

The point is never losing an agent when the engagement moves. Transports
and C2 endpoints are **runtime config**, and each agent carries several
ways to reach you: persistent **TCP**, **HTTP** beacons, **HTTPS**
(beacons POST through the VM's libcurl layer), and **link** mode where
an agent relays downstream agents through its own socket. `c2 set
transport ...`, `c2 set host ...`, `c2 set port ...` apply on the next
beacon cycle and flip the connection mid-engagement, no re-drop, no
second binary. `c2 set poll` / `c2 set jitter` shape the rhythm the same
way.

### Hook the beacon's Sleep, from a job <a id="hooks"></a>

![](demos/demo-hooks.gif)

A job installs a dispatch hook on the agent's own sleep API and stays
resident: every sleep call lands in bytecode, which XOR-encrypts the
payload in memory for the whole wait and restores it on wake. A second,
unrelated job triggers the hook without knowing it exists (`vm hooks`
lists what is live). This is the Ekko-style sleep obfuscation pattern:
done from bytecode, nothing patched on disk, nothing loaded twice.

### A crashing job never kills the beacon <a id="robust"></a>

![](demos/demo-robust.gif)

A payload that divides by zero reports its failure and is gone; the VM
state (stack, frames, memory, sockets) is exactly what it was before.
Introspection (`vm stat`, `vm mem`) is how you check a beacon that has
been up for days.

### Recon without the loud binaries <a id="recon"></a>

![](demos/demo-recon.gif)

DNS and LDAP through raw FFI sockets, no `nslookup`, no `ldapsearch`,
no child process, nothing EDRs like to see alongside an implant. Windows
twins cover `DsGetDcName`, NetApi32 users/groups/sessions/shares, the
Toolhelp snapshot walk, same zero-fork discipline.

### Chain agents behind a single exit <a id="chain"></a>

![](demos/demo-chain.gif)

An agent in link mode accepts TCP from downstream agents and multiplexes
them to your console through itself: two agents, one network exit,
remote jobs answered through the relay. Segment pivoting without new
beachheads, the second agent in the demo is reached purely through the
first one's socket.

## The loop, in practice

```sh
# one terminal: your console
python3 server/taranis_server.py --port 9001

# the target: one binary, one line
./mbc -n agents/taranis_agent.bc
```

```sh
taranis> use 1
taranis(1·linux)> runbc sysinfo
taranis(1·linux)> runbc proc_list
taranis(1·linux)> download /etc/hostname hostname.txt
taranis(1·linux)> c2 jitter 400          # beacon now sleeps 0–800ms extra
```

For directory recon the console carries AD-shaped builtins:

```sh
taranis(1·linux)> dns _ldap._tcp.dc._msdcs.corp.local srv   # find the DCs
taranis(2·win)>   ad dc                                      # DC + forest + sites
taranis(2·win)>   ad sessions                                # who is connected now
taranis(2·win)>   ldap ou=people,dc=corp,dc=local "(objectClass=person)" \
                         bind=corp\jdupont pass=...
```

## Modules: written like normal code

Jobs are TLG (`.tlg`), compiled to bytecode. If you can read Python, you
can read an implant module:

```python
lib("kernel32.dll")
extern("BOOL WINAPI GetComputerNameW(LPWSTR lpBuffer, LPDWORD nSize)")

def main():
    config.set("POLY", "FFI", 1)
    print("hostname:", GetComputerNameW())   # the extern auto-wraps OUT WSTR
```

The interesting part is the FFI layer: resolve a symbol by name, call it,
pass `mem.ptr(...)` buffers for structs, the same workflow you'd use in
C, here scripted. Each native call runs under the fault guard; get the
signature wrong and you get an error value, not a dead implant.
`wrappers/` ships a pack of ready-made modules for both platforms,
runnable from the console by bare name.

## Under the hood

| piece | what it is |
|---|---|
| `src/` | C11 VM (stack, procs, typed config), hostcalls, platform layer |
| `tools/` | `taranis_lang` compiler, `bcasm` assembler, debugger, test harnesses |
| `wrappers/` | the purple-team module pack |
| `agents/` | the bytecode agent + server-side builtins |
| `server/` | the operator console server (dynamic listeners, sqlite state, remote baking of configured agents), the operator client |
| `demos/` | demo capture and render scripts, demo payloads |
| `docs/` | full documentation, in English |

Tests matter here, the repo runs a full regression on every change: VM
unit tests, bytecode suites, native-FFI suites (including deliberate
faults), wrapper smoke, a real server+agent end-to-end (TCP and HTTP,
including an agent that re-points its C2 live), and the cross-build.

```sh
bash tools/test_nonregression.sh
python3 tools/test_taranis_e2e.py
```

Defenders: yes, read the source. Detection engineering against tooling
you fully understand is the entire point of purple work.

## A note on scope

MBC ships no exploits, no evasion tricks, no credential theft. It is a
programmable runtime for authorized engagements, the payload of the
payload is yours, and the operator shoulders the authorization checks.
Use it on networks you are paid to be on.
