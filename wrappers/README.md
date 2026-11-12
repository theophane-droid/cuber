# Job wrappers (ready-to-use MBC1 modules)

**House rule: introspection wrappers never spawn system commands.** Process
listing, user identity, environment, machine name are read through the OS
APIs and pseudo-filesystems instead - `/proc` scanning on Linux, dynamic-FFI
system-API calls on Windows (Toolhelp32, GetUserNameW, GetComputerNameW,
GetEnvironmentStringsA...). Nothing shows up as a `cmd.exe` / `sh` child
process. `exec_capture` is the only wrapper that runs a program, because
that is its documented purpose; it is the explicit opt-in, not a building
block for the others.

Each file here is a small, self-contained job module written in the MBC1
language (`tlg` source, compiled `.bc` bytecode). They run in two modes:

- under the Taramis management server (as remote jobs), and
- standalone on any machine via the `mbc` runner.

Wrappers declare the policies they need themselves (via `config.set`), so
they work unchanged against an agent that runs with the requested policy
flags (`-n`, `-p`, or `BCVM_ALLOW_*` environment variables).

## Build and smoke-test

```sh
bash wrappers/build.sh          # compiles all wrappers + smoke tests them
```

Wrappers are compiled into the dedicated job namespace used by the
management server: procedure IDs start at 3000 (helpers at 6000) and global
slots start at 0. That is what keeps dynamically imported jobs from colliding
with the host program that runs them (see `docs/agent.md`).

## Files

| wrapper        | does what                                        | args                                | policies |
|----------------|--------------------------------------------------|-------------------------------------|----------|
| `sysinfo`      | platform, pointer width, cwd, monotonic time    | -                                   | FS (cwd) |
| `fs_list`      | directory listing                                | `[path]` (default `.`)              | FS       |
| `file_peek`    | file size + hex dump of the first bytes          | `<path> [max_bytes]`                | FS       |
| `file_write`   | write arguments as a line of text to a file     | `<path> <text...>`                  | FS       |
| `net_probe`    | TCP connect probe                                | `<host> <port>`                     | NETWORK  |
| `exec_capture` | run a program, print captured stdout             | `<cmd> [one arg]`                   | PROCESS  |
| `native_os_pid`   | native OS PID via dynamic FFI (getpid / GetCurrentProcessId) | -                        | FFI      |
| `ps`          | process list, zero fork: /proc walk (Linux) / Toolhelp32 FFI (Windows) | -        | FS (Linux) / FFI (Windows) |
| `whoami`      | current user: /proc+/etc/passwd (Linux) / GetUserNameW FFI (Windows) | -  | FS (Linux) / FFI (Windows) |
| `env`         | environment dump: /proc/self/environ (Linux) / GetEnvironmentStringsA walk (Windows) | - | FS (Linux) / FFI (Windows) |
| `hostname`    | machine name: /proc/sys/kernel/hostname (Linux) / GetComputerNameW FFI (Windows) | - | FS (Linux) / FFI (Windows) |
| `c2set`       | change the live agent C2 profile (console `c2` uses it)  | `<KEY> <value>`                   | -        |

## Usage examples

Standalone (compile + run + arguments in one command):

```sh
BCVM_ALLOW_FS=1 python3 tools/taramis_lang.py wrappers/fs_list.tlg --run -- /etc
```

Note: arguments after `--` (or the input path) are passed to the bytecode as
runtime argv (`args.count()` / `args.get()` / `args.get_int()`).

Under the management server (agent session started with `use <id>`):

```
taramis(agent:1)> runbc wrappers/fs_list.bc /etc
taramis(agent:1)> runbc wrappers/exec_capture.bc hostname
taramis(agent:1)> runbc wrappers/file_peek.bc /etc/hostname 16
```

Job arguments after the module path are forwarded to the bytecode the same
way. Output printed by jobs is streamed back to the operator console.

## Writing your own wrapper

1. Write `mywrapper.tlg` in the MBC1 language (Python subset; see
   `docs/mbc1_language.md` and `docs/mbc1_guide.md`).
2. Call `config.set("POLY", ...)` for any policy it expects (FS, PROCESS, ...).
3. Read inputs from `args.*` so the module works in both modes.
4. Compile into the job namespace:

   ```sh
   python3 tools/taramis_lang.py wrappers/mywrapper.tlg \
       -o wrappers/mywrapper.bc --pid-base 3000 --helper-base 6000
   ```

5. Ship it: `runbc wrappers/mywrapper.bc [args...]`.

Keep jobs small. Each job's lifetime is short: the standard agent imports the
job, runs it, and unloads its procedures (pids 3000-64999) afterwards.
