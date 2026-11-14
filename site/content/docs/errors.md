---
title: "Error codes and fault reporting"
---


All VM errors are typed codes from the `BcErr` enum (`include/bcvm.h`).
Host programs can map them to a human-readable string with
`const char* bcvm_errstr(int err)` (implemented in `src/util.c`), the `cuber`
runner prints it on failure:

```
cuber: runtime error 62 (procedure argument count mismatch)
```

## Codes

| Code | Name | Meaning |
|---:|---|---|
| 0 | OK | no error |
| 1 | STEP_LIMIT | instruction budget exhausted |
| 2 | STACK_OVER | VM stack overflow |
| 3 | STACK_UNDER | VM stack underflow |
| 4 | CONST_OOB | constant/global index out of range |
| 5 | CODE_OOB | instruction pointer outside the code section |
| 6 | TYPE | wrong value type for an operation |
| 7 | DIV_ZERO | integer or float division by zero |
| 8 | HOSTCALL | a hostcall failed |
| 20 | POLICY_NET | network denied by policy |
| 21 | POLICY_PROC | process execution denied by policy |
| 22 | POLICY_FS | filesystem denied by policy |
| 23 | FS_PATH | path outside the `FS_ROOT` jail |
| 30 | NET_FAIL | network operation failed |
| 31 | FS_FAIL | filesystem operation failed |
| 32 | PROC_FAIL | process execution failed |
| 40 | REGEX_UNAVAIL | regex engine not available on this build |
| 41 | UNSUPPORTED | unsupported opcode/operation |
| 50 | CFG_NOTFOUND | config entry not found |
| 51 | CFG_OVERFLOW | config table overflow |
| 60 | OOM | out of memory |
| 61 | PROC_NOTFOUND | CALLP to an unregistered procedure |
| 62 | PROC_BADARGS | CALLP with the wrong argument count |
| 63 | PROC_TABLE_FULL | procedure table exhausted |
| 64 | PROC_STACK_OVER | call depth limit reached |
| 65 | PROC_NOFRAME | RET/ARG outside a procedure frame |
| 66 | PROC_OOB | invalid return offset in a frame |
| 67 | BC_FORMAT | invalid bytecode blob |
| 68 | PROC_IMPORT | module import failed |

## Reading errors from bytecode

- `GETERR` pushes the last error code on the VM stack.
- With fail-fast disabled (`VMRT/NOFL`, see `security_policy.md`), execution
  continues after an error and `GETERR` reports what happened last.

## Value-based (non-raising) error channels

Some hostcalls report failure as *values* instead of raising, so supervision
code can react without unwinding:

| Hostcall | Failure signature |
|---|---|
| `FFI_CALL` | returns `nil` on a native fault and sets `FFI_LAST_ERR = 6`; other FFI errors set codes 1-5 (see `cube_native_ffi.md`) |
| `NET_CONNECT_TRY` / `NET_SEND_TRY` | return `-1` |
| `NET_RECV_TRY` | returns `""` |
| `FILE_READ` etc. | raise normally (policy failures raise, I/O results are values) |
| `PROC_IMPORT` hostcall | returns `0` on success, else the `BcErr` code as an int |

## Native FFI fault guard

Dynamic native calls have no signature information; a mismatched argument can
segfault. Every FFI call executes under `sys_ffi_call_guarded()`:

- POSIX: SIGSEGV/SIGBUS/SIGFPE/SIGILL are caught with `sigsetjmp` /
  `siglongjmp` around the call.
- Windows: a vectored exception handler plus `setjmp`/`longjmp` catches
  access violations, illegal instructions and divide-by-zero. Stack overflow
  is deliberately **not** recovered (never safe to continue).

The guard is active process-wide while a native call executes, on a per-thread
basis, and never changes handlers permanently (previous handlers are
restored).

`CALLP` statuses: procedures report `(status, result)` pairs to their caller
through `RET`. The `CALLP` opcode itself pushes `(status, nil)` when the
called proc is missing or has a bad argc, so callers can branch on status
(see `system_procs.md`; CUBE exposes this as `callp`/`calltry`).
