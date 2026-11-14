# Demo GIFs

The GIFs embedded in the README. Everything in them is a REAL run —
console + agent over the wire, actual binaries, real timings. The only
thing staged for the camera is the identity of the capture machine
(hostname shown on film is a prop, scratch dirs are renamed to a
fictitious lab directory); `capture_transcripts.py` applies that mapping.

| gif | scenario |
|---|---|
| `demo-deploy.gif` | engine sizes (Linux ~70 KB / Windows ~78 KB), PE cross-build, agent bytecode < 10 KB |
| `demo-console.gif` | operator console: agents, use, file recon, loaded modules |
| `demo-ffi.gif` | `runbc` of a job that resolves `uname`/`sysconf` by name and decodes `struct utsname` live (`vm ffi`) |
| `demo-crossplat.gif` | same bytecode on the Linux build and the Windows exe (Wine) |
| `demo-c2ops.gif` | live C2 reconfiguration (poll/jitter), domain inventory |
| `demo-hooks.gif` | sleep-obfuscation hook installed from a job, persisting across jobs (`vm hooks`) |
| `demo-robust.gif` | crashing job reported, VM state unchanged, agent alive |
| `demo-recon.gif` | DNS + free LDAP search over raw FFI, zero fork |
| `demo-chain.gif` | agent chaining: two agents, one network exit, jobs through the relay |

## Regenerate

```sh
python3 demos/capture_transcripts.py   # runs the real stack (needs the ldap docker for demo-recon)
python3 demos/render_gifs.py           # PIL + ffmpeg -> demos/demo-*.gif
```

The demo payloads live in `demos/payloads/` (FFI sysinfo, persistent
sleep hook + trigger job, crash probe). Look and pacing (colors, typing speed,
holds) can be tuned in `render_gifs.py`.
