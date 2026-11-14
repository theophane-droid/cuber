/* hostcall layer: process execution and streaming translators */

#include "host_internal.h"

int host_proc_exec(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_process(vm) != 0)
    return -1;
  if (argc < 1)
    return -1;
  if (args[0].type != VAL_STRING)
    return -1;
  const char *prog = _bc_str_cstr(args[0].as.s);
  /* Build argv */
  const char *argv[BCVM_MAX_HOSTCALL_ARGS + 2] = {0};
  argv[0] = prog;
  int n = 1;
  for (int i = 1; i < argc && n < BCVM_MAX_HOSTCALL_ARGS + 1; i++) {
    if (args[i].type != VAL_STRING)
      return -1;
    argv[n++] = _bc_str_cstr(args[i].as.s);
  }
  argv[n] = NULL;
  struct ProcResult pr = {0};
  if (platform_exec(prog, argv, &pr) != 0)
    return -1;
  return push_val(vm, _bc_make_int(pr.exit_code));
}


int host_proc_run_capture(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_process(vm) != 0)
    return -1;
  if (argc < 1 || args[0].type != VAL_STRING)
    return -1;
  const char *prog = _bc_str_cstr(args[0].as.s);
  const char *argvv[BCVM_MAX_HOSTCALL_ARGS + 2] = {0};
  argvv[0] = prog;
  int n = 1;
  for (int i = 1; i < argc && n < BCVM_MAX_HOSTCALL_ARGS + 1; i++) {
    if (args[i].type != VAL_STRING)
      return -1;
    argvv[n++] = _bc_str_cstr(args[i].as.s);
  }
#ifndef _WIN32
  int fds[2];
  if (pipe(fds) != 0)
    return -1;
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, fds[1], STDOUT_FILENO);
  posix_spawn_file_actions_adddup2(&fa, fds[1], STDERR_FILENO);
  posix_spawn_file_actions_addclose(&fa, fds[0]);
  pid_t pid = 0;
  int rc = posix_spawnp(&pid, prog, &fa, NULL, (char *const *)argvv, environ);
  posix_spawn_file_actions_destroy(&fa);
  if (rc != 0) {
    close(fds[0]);
    close(fds[1]);
    return -1;
  }
  close(fds[1]);
  size_t cap = 8192, len = 0;
  char *buf = (char *)malloc(cap);
  if (!buf) {
    close(fds[0]);
    return -1;
  }
  for (;;) {
    char tmp[4096];
    ssize_t r = read(fds[0], tmp, sizeof(tmp));
    if (r < 0) {
      free(buf);
      close(fds[0]);
      return -1;
    }
    if (r == 0)
      break;
    if (len + (size_t)r + 1 > cap) {
      cap = (cap + r + 8192) * 2;
      buf = (char *)realloc(buf, cap);
      if (!buf) {
        close(fds[0]);
        return -1;
      }
    }
    memcpy(buf + len, tmp, (size_t)r);
    len += (size_t)r;
  }
  close(fds[0]);
  int status = 0;
  waitpid(pid, &status, 0);
  buf[len] = '\0';
  struct Value v = _bc_make_string(buf, len);
  free(buf);
  return push_val(vm, v);
#else
  SECURITY_ATTRIBUTES sa = {sizeof(SECURITY_ATTRIBUTES), NULL, TRUE};
  HANDLE hRead = NULL, hWrite = NULL;
  if (!CreatePipe(&hRead, &hWrite, &sa, 0))
    return -1;
  if (!SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0)) {
    CloseHandle(hRead);
    CloseHandle(hWrite);
    return -1;
  }
  size_t cmdcap = 1024;
  char *cmd = (char *)malloc(cmdcap);
  if (!cmd) {
    CloseHandle(hRead);
    CloseHandle(hWrite);
    return -1;
  }
  size_t L = 0;
  for (int i = 0; i < n; i++) {
    const char *a = argvv[i];
    size_t al = strlen(a);
    if (L + al + 3 >= cmdcap) {
      cmdcap = (cmdcap + al + 1024) * 2;
      cmd = (char *)realloc(cmd, cmdcap);
      if (!cmd) {
        CloseHandle(hRead);
        CloseHandle(hWrite);
        return -1;
      }
    }
    cmd[L++] = '"';
    memcpy(cmd + L, a, al);
    L += al;
    cmd[L++] = '"';
    cmd[L++] = ' ';
  }
  if (L > 0)
    cmd[L - 1] = '\0';
  else
    cmd[L] = '\0';
  STARTUPINFOA si;
  PROCESS_INFORMATION pi;
  ZeroMemory(&si, sizeof(si));
  ZeroMemory(&pi, sizeof(pi));
  si.cb = sizeof(si);
  si.dwFlags |= STARTF_USESTDHANDLES;
  si.hStdOutput = hWrite;
  si.hStdError = hWrite;
  si.hStdInput = NULL;
  BOOL ok =
      CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
  free(cmd);
  CloseHandle(hWrite);
  if (!ok) {
    CloseHandle(hRead);
    return -1;
  }
  size_t cap = 8192, len = 0;
  char *buf = (char *)malloc(cap);
  if (!buf) {
    CloseHandle(hRead);
    TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return -1;
  }
  for (;;) {
    char tmp[4096];
    DWORD got = 0;
    BOOL r = ReadFile(hRead, tmp, sizeof(tmp), &got, NULL);
    if (!r)
      break;
    if (got == 0)
      break;
    if (len + got + 1 > cap) {
      cap = (cap + got + 8192) * 2;
      buf = (char *)realloc(buf, cap);
      if (!buf) {
        CloseHandle(hRead);
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return -1;
      }
    }
    memcpy(buf + len, tmp, got);
    len += got;
  }
  CloseHandle(hRead);
  WaitForSingleObject(pi.hProcess, INFINITE);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  buf[len] = '\0';
  struct Value v = _bc_make_string(buf, len);
  free(buf);
  return push_val(vm, v);
#endif
}

int host_proc_run_stream_open(struct VM *vm, int argc,
                                     struct Value *args) {
  if (check_policy_process(vm) != 0)
    return -1;
  if (argc < 1 || args[0].type != VAL_STRING)
    return -1;
  const char *prog = _bc_str_cstr(args[0].as.s);
  const char *argvv[BCVM_MAX_HOSTCALL_ARGS + 2] = {0};
  argvv[0] = prog;
  int n = 1;
  for (int i = 1; i < argc && n < BCVM_MAX_HOSTCALL_ARGS + 1; i++) {
    if (args[i].type != VAL_STRING)
      return -1;
    argvv[n++] = _bc_str_cstr(args[i].as.s);
  }
  int handle = proc_alloc_slot();
  if (!handle)
    return -1;
  ProcStreamEnt *e = proc_get(handle);
#ifndef _WIN32
  int fds[2];
  if (pipe(fds) != 0) {
    proc_free(handle);
    return -1;
  }
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, fds[1], STDOUT_FILENO);
  posix_spawn_file_actions_adddup2(&fa, fds[1], STDERR_FILENO);
  posix_spawn_file_actions_addclose(&fa, fds[0]);
  pid_t pid = 0;
  if (posix_spawnp(&pid, prog, &fa, NULL, (char *const *)argvv, environ) != 0) {
    posix_spawn_file_actions_destroy(&fa);
    close(fds[0]);
    close(fds[1]);
    proc_free(handle);
    return -1;
  }
  posix_spawn_file_actions_destroy(&fa);
  close(fds[1]);
  int flags = fcntl(fds[0], F_GETFL, 0);
  fcntl(fds[0], F_SETFL, flags | O_NONBLOCK);
  e->pid = pid;
  e->fd = fds[0];
#else
  SECURITY_ATTRIBUTES sa = {sizeof(SECURITY_ATTRIBUTES), NULL, TRUE};
  if (!CreatePipe(&e->hRead, &e->hWrite, &sa, 0)) {
    proc_free(handle);
    return -1;
  }
  if (!SetHandleInformation(e->hRead, HANDLE_FLAG_INHERIT, 0)) {
    proc_free(handle);
    return -1;
  }
  size_t cmdcap = 1024;
  char *cmd = (char *)malloc(cmdcap);
  if (!cmd) {
    proc_free(handle);
    return -1;
  }
  size_t L = 0;
  for (int i = 0; i < n; i++) {
    const char *a = argvv[i];
    size_t al = strlen(a);
    if (L + al + 3 >= cmdcap) {
      cmdcap = (cmdcap + al + 1024) * 2;
      cmd = (char *)realloc(cmd, cmdcap);
      if (!cmd) {
        proc_free(handle);
        return -1;
      }
    }
    cmd[L++] = '"';
    memcpy(cmd + L, a, al);
    L += al;
    cmd[L++] = '"';
    cmd[L++] = ' ';
  }
  if (L > 0)
    cmd[L - 1] = '\0';
  else
    cmd[L] = '\0';
  STARTUPINFOA si;
  PROCESS_INFORMATION pi;
  ZeroMemory(&si, sizeof(si));
  ZeroMemory(&pi, sizeof(pi));
  si.cb = sizeof(si);
  si.dwFlags |= STARTF_USESTDHANDLES;
  si.hStdOutput = e->hWrite;
  si.hStdError = e->hWrite;
  si.hStdInput = NULL;
  BOOL ok =
      CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
  free(cmd);
  if (!ok) {
    proc_free(handle);
    return -1;
  }
  CloseHandle(e->hWrite);
  e->hWrite = NULL;
  e->hProcess = pi.hProcess;
  e->hThread = pi.hThread;
#endif
  return push_val(vm, _bc_make_int(handle));
}

int host_proc_run_stream_read(struct VM *vm, int argc,
                                     struct Value *args) {
  if (argc < 1 || args[0].type != VAL_INT)
    return -1;
  int handle = (int)args[0].as.i;
  int maxb = 4096;
  int timeout = 0;
  if (argc >= 2 && args[1].type == VAL_INT)
    maxb = (int)args[1].as.i;
  if (argc >= 3 && args[2].type == VAL_INT)
    timeout = (int)args[2].as.i;
  if (maxb <= 0)
    maxb = 4096;
  ProcStreamEnt *e = proc_get(handle);
  if (!e)
    return -1;
#ifndef _WIN32
  char *out = (char *)malloc((size_t)maxb + 1);
  if (!out)
    return -1;
  size_t got = 0;
  int waited = 0;
  for (;;) {
    ssize_t r = read(e->fd, out + got, (size_t)(maxb - got));
    if (r > 0) {
      got += (size_t)r;
      break;
    }
    if (r == 0) {
      break;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      if (waited >= timeout)
        break;
      platform_sleep_ms(10);
      waited += 10;
      continue;
    } else {
      free(out);
      return -1;
    }
  }
  out[got] = '\0';
  struct Value v = _bc_make_string(out, got);
  free(out);
  return push_val(vm, v);
#else
  char *out = (char *)malloc((size_t)maxb + 1);
  if (!out)
    return -1;
  size_t got = 0;
  DWORD avail = 0;
  int waited = 0;
  for (;;) {
    if (!PeekNamedPipe(e->hRead, NULL, 0, NULL, &avail, NULL))
      break;
    if (avail == 0) {
      if (waited >= timeout)
        break;
      platform_sleep_ms(10);
      waited += 10;
      continue;
    }
    DWORD toread = (DWORD)((avail < (DWORD)maxb) ? avail : (DWORD)maxb);
    DWORD rd = 0;
    if (!ReadFile(e->hRead, out, toread, &rd, NULL)) {
      break;
    }
    got = rd;
    break;
  }
  out[got] = '\0';
  struct Value v = _bc_make_string(out, got);
  free(out);
  return push_val(vm, v);
#endif
}

int host_proc_run_stream_close(struct VM *vm, int argc,
                                      struct Value *args) {
  if (argc < 1 || args[0].type != VAL_INT)
    return -1;
  int handle = (int)args[0].as.i;
  ProcStreamEnt *e = proc_get(handle);
  if (!e)
    return -1;
  int exitc = -1;
#ifndef _WIN32
  int status = 0;
  waitpid(e->pid, &status, 0);
  if (WIFEXITED(status))
    exitc = WEXITSTATUS(status);
  if (e->fd > 0) {
    close(e->fd);
    e->fd = -1;
  }
#else
  WaitForSingleObject(e->hProcess, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(e->hProcess, &code);
  exitc = (int)code;
#endif
  proc_free(handle);
  return push_val(vm, _bc_make_int((int64_t)exitc));
}


int host_proc_import(struct VM *vm, int argc, struct Value *args) {
  BCVM_DBG("PROC_IMPORT argc=%d", argc);
  int err = 0;
  if (argc != 3) { err = BCERR_TYPE; goto done; }
  if (args[0].type != VAL_INT || args[1].type != VAL_INT) { err = BCERR_TYPE; goto done; }
  int64_t proc_id = args[0].as.i;
  int64_t pargc = args[1].as.i;
  if (proc_id < 0 || proc_id > 0xFFFF || pargc < 0 || pargc > 0xFF) { err = BCERR_PROC_BADARGS; goto done; }

  const uint8_t *buf = NULL;
  size_t len = 0;
  if (args[2].type == VAL_BYTES) {
    if (!args[2].as.by) { err = BCERR_TYPE; goto done; }
    buf = (const uint8_t *)args[2].as.by->data;
    len = args[2].as.by->len;
  } else if (args[2].type == VAL_STRING) {
    if (!args[2].as.s) { err = BCERR_TYPE; goto done; }
    buf = (const uint8_t *)_bc_str_cstr(args[2].as.s);
    len = _bc_str_len(args[2].as.s);
  } else {
    err = BCERR_TYPE; goto done;
  }

  if (vm_proc_import(vm, (uint16_t)proc_id, (uint8_t)pargc, buf, len) != 0) {
    err = vm->last_error ? vm->last_error : BCERR_PROC_IMPORT;
    goto done;
  }
  err = 0;

done:
  if (vm->sp >= BCVM_MAX_STACK) return -1;
  vm->stack[vm->sp++] = _bc_make_int(err);
  return 0;
}

/* PROC_CLEAR(min_pid:int, max_pid:int) -> number of removed procedures.
   Deletes dynamically imported module procedures (see docs/agent.md for the
   recommended proc id ranges). Used by long-running hosts to unload job modules. */
int host_proc_clear(struct VM *vm, int argc, struct Value *args) {
  if (argc != 2 || args[0].type != VAL_INT || args[1].type != VAL_INT) return -1;
  int64_t lo = args[0].as.i, hi = args[1].as.i;
  if (lo < 0 || hi < lo || hi > 0xFFFF) return -1;
  int removed = bcvm_proc_clear(vm, (uint16_t)lo, (uint16_t)hi);
  return push_val(vm, _bc_make_int((int64_t)removed));
}

/* ERRSTR(err:int) -> human-readable error name (bcvm_errstr table). */
