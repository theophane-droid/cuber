# MBC — a bytecode implant you actually want to operate

MBC is a tiny bytecode VM for adversary-emulation and purple-team work.
Drop one binary on a box, and from that point on you barely touch the
machine again: everything the operator does afterwards — recon, module
runs, tooling, cleanup — is bytecode, sent over the wire and executed by
the VM.

The rest of this page is demonstrations, because that is what the tool is:
everything below is a real run (console + agent over the wire, actual
binaries, real timings). Only the identity of the demo machine is staged
— the hostname on screen is a prop; nothing else is scripted.

## Why bother with a bytecode implant

**Dynamic EDR testing.** The point of testing an EDR is not to watch it
catch defaults — it is to feed it the exact conditions you want to
measure. Here, every capability is a bytecode module you compose:
run the silent variant of a tactic, then the loud one, swap one FFI
call, reorder two jobs, and diff the telemetry. Because the engine is
one small, boring binary and the interesting behavior is all
bytecode you send at runtime, you can regression-test a fleet of
EDR versions against byte-identical exercise suites — vendor updates
included.

**Red-team exercises on authorized ground.** Beacons, jitter, C2
repointing mid-exercise, transports (TCP/HTTP), agent chaining behind a
single exit, upload/download — the whole daily workflow of an
engagement, without pulling commercial C2 infrastructure into scope.
The exercise is about tradecraft, not about which license you bought.

**Purple-team work that actually closes loops.** Both sides see the same
ground truth: the exact bytecode that ran, the jobs that failed, the
flags that were flipped at runtime. Detection engineers can replay
captured job bytes through their stack, defenders read the source of
every technique they are supposed to catch — no obscurity, no
"trust the vendor" gaps, and training value that survives the exercise.

**Instrumenting the OS without recompiling anything.** Dynamic FFI turns
every library on the box into an API you call by name from a job;
dispatch hooks redefine the agent's own API behavior at runtime (the
sleep-obfuscation demo does it in ~20 lines of TLG). Testing "what
would the tool do if this call failed / slept / was denied" becomes a
payload you send, not a patch you write.

**A runtime that survives abuse.** Fault-guarded native calls, deny-by-
default policies, per-job memory scoping, self-introspection (`vm`)
— and a hard rule that a custom payload that divides by zero costs
you one job report, never the beacon. Good tooling for good exercises.

**Small on purpose.** ~70 KB engine, <10 KB agent, one C11 codebase
for Linux and Windows. Small auditable surface for defenders, tiny
delivery footprint for operators, and the cross-build is a fixed
regression, not a hope.

All of that ships without weaponization: no exploits, no credential
theft, no built-in evasion — MBC is a programmable exercise runtime;
what you choose to run on it is yours to justify.

## Demonstrations

### Build once, run anywhere <a id="deploy"></a>

![](demos/demo-deploy.gif)

The whole engine in one C11 codebase: the Linux binary is ~70 KB, the
Windows build (cross-compiled straight from Linux with MinGW) is ~78 KB,
and the agent — its own bytecode — is under 10 KB. Capabilities are
removable bytecode modules, never compiled in.

### The operator console <a id="console"></a>

![](demos/demo-console.gif)

The console is where an exercise happens: agents register, you pick one,
and from there every interaction is a job — stream output, repeat the
last job with an empty line. The `modules` command shows what the beacon
process actually has loaded; directory listing, file reads and the recon
builtins fork nothing.

### Dynamic FFI, from a job, on the connected agent <a id="ffi"></a>

![](demos/demo-ffi.gif)

The payload below is a whole job — sent to the live agent with `runbc`:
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
agent can decide to call at runtime — `vm ffi` lists what is resolved,
and every call runs under the fault guard (a bad signature is an error
value, not a dead beacon).

### Same bytecode on Linux and Windows <a id="crossplat"></a>

![](demos/demo-crossplat.gif)

One bytecode file, two runtimes: the Linux build and the cross-compiled
Windows `mbc.exe` (here under Wine) produce the same result. The
cross-build is warning-clean and part of the regression suite.

### Reconfigure the beacon at runtime <a id="c2ops"></a>

![](demos/demo-c2ops.gif)

`c2 show` reads the live C2 profile from the agent's config store;
`c2 set poll`, `c2 set jitter` (and transport switches) apply on the next
beacon cycle — no re-dropping, no second binary.

### Hook the beacon's Sleep, from a job <a id="hooks"></a>

![](demos/demo-hooks.gif)

A job installs a dispatch hook on the agent's own sleep API and stays
resident: every sleep call lands in bytecode, which XOR-encrypts the
payload in memory for the whole wait and restores it on wake. A second,
unrelated job triggers the hook without knowing it exists (`vm hooks`
lists what is live). This is the Ekko-style sleep obfuscation pattern —
done from bytecode, nothing patched on disk, nothing loaded twice.

### A crashing job never kills the beacon <a id="robust"></a>

![](demos/demo-robust.gif)

A payload that divides by zero reports its failure and is gone; the VM
state (stack, frames, memory, sockets) is exactly what it was before.
Introspection (`vm stat`, `vm mem`) is how you check a beacon that has
been up for days.

### Recon without the loud binaries <a id="recon"></a>

![](demos/demo-recon.gif)

DNS and LDAP through raw FFI sockets — no `nslookup`, no `ldapsearch`,
no child process, nothing EDRs like to see alongside an implant. Windows
twins cover `DsGetDcName`, NetApi32 users/groups/sessions/shares, the
Toolhelp snapshot walk — same zero-fork discipline.

### Chain agents behind a single exit <a id="chain"></a>

![](demos/demo-chain.gif)

An agent in link mode accepts TCP from downstream agents and multiplexes
them to your console through itself: two agents, one network exit,
remote jobs answered through the relay. Segment pivoting without new
beachheads — the second agent in the demo is reached purely through the
first one's socket.

## The loop, in practice

```sh
# one terminal: your console
python3 server/taramis_server.py --port 9001

# the target: one binary, one line
./mbc -n agents/taramis_agent.bc
```

```sh
taramis> use 1
taramis(1·linux)> runbc sysinfo
taramis(1·linux)> runbc proc_list
taramis(1·linux)> download /etc/hostname hostname.txt
taramis(1·linux)> c2 jitter 400          # beacon now sleeps 0–800ms extra
```

For directory recon the console carries AD-shaped builtins:

```sh
taramis(1·linux)> dns _ldap._tcp.dc._msdcs.corp.local srv   # find the DCs
taramis(2·win)>   ad dc                                      # DC + forest + sites
taramis(2·win)>   ad sessions                                # who is connected now
taramis(2·win)>   ldap ou=people,dc=corp,dc=local "(objectClass=person)" \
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
pass `mem.ptr(...)` buffers for structs — the same workflow you'd use in
C, here scripted. Each native call runs under the fault guard; get the
signature wrong and you get an error value, not a dead implant.
`wrappers/` ships a pack of ready-made modules for both platforms,
runnable from the console by bare name.

## Under the hood

| piece | what it is |
|---|---|
| `src/` | C11 VM (stack, procs, typed config), hostcalls, platform layer |
| `tools/` | `taramis_lang` compiler, `bcasm` assembler, debugger, test harnesses |
| `wrappers/` | the purple-team module pack |
| `agents/` | the bytecode agent + server-side builtins |
| `server/` | the operator console (TCP + HTTP beacon listeners) |
| `demos/` | demo capture and render scripts, demo payloads |
| `docs/` | full documentation, in English |

Tests matter here — the repo runs a full regression on every change: VM
unit tests, bytecode suites, native-FFI suites (including deliberate
faults), wrapper smoke, a real server+agent end-to-end (TCP and HTTP,
including an agent that re-points its C2 live), and the cross-build.

```sh
bash tools/test_nonregression.sh
python3 tools/test_taramis_e2e.py
```

Defenders: yes, read the source. Detection engineering against tooling
you fully understand is the entire point of purple work.

## A note on scope

MBC ships no exploits, no evasion tricks, no credential theft. It is a
programmable runtime for authorized exercises — the payload of the
payload is yours, and the operator shoulders the authorization checks.
Use it on networks you are paid to be on.
