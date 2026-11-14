# Demo GIFs

Ten candidate demos for the project header, all recorded from REAL runs
(live server + agent console, actual binaries; the window is a stylized
terminal replaying the genuine captured output).

| # | file | shows |
|---|------|-------|
| 1 | `candidates/demo-quickstart.gif` | compile `.mbc1` -> 565-byte bytecode -> run it |
| 2 | `candidates/demo-console.gif` | operator console: agents, use, pwd, ls, jobs |
| 3 | `candidates/demo-zerofork.gif` | zero-fork builtins: id, uptime, netstat, whoami |
| 4 | `candidates/demo-c2.gif` | live C2 reconfiguration: poll/jitter at runtime |
| 5 | `candidates/demo-vm.gif` | live VM introspection: stat + config store |
| 6 | `candidates/demo-recon.gif` | DNS + free LDAP search over raw FFI |
| 7 | `candidates/demo-transfer.gif` | upload / cat / download through the beacon |
| 8 | `candidates/demo-chain.gif` | agent chaining through a single exit node |
| 9 | `candidates/demo-sleep_hook.gif` | sleep obfuscation: memory encrypted during Sleep |
| 10 | `candidates/demo-win_hook.gif` | cross-compiled Windows agent, CreateRemoteThread denied |

## Regenerate

```sh
python3 demos/capture_transcripts.py   # runs the real stack, needs the ldap docker for #6
python3 demos/render_gifs.py            # PIL + ffmpeg, writes candidates/
```

Tweak the look in `demos/render_gifs.py` (colors, size, typing speed).
