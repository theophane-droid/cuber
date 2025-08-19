
#include "host.h"
#include "bytecode.h"
#include "host_ffi.h"
#include "platform.h"
#include "policy.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fileapi.h>
#include <processthreadsapi.h>
#include <windows.h>
#endif
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/statvfs.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
extern char **environ;
/* from value.c */
/* --- Process streaming table --- */
#define MAX_PROC_ENTRIES 16
typedef struct ProcEnt {
  int in_use;
#ifndef _WIN32
  pid_t pid;
  int fd; /* read end */
#else
  HANDLE hProcess;
  HANDLE hThread;
  HANDLE hRead;
  HANDLE hWrite;
#endif
} ProcEnt;

static ProcEnt g_procs[MAX_PROC_ENTRIES];

static int proc_alloc_slot(void) {
  for (int i = 0; i < MAX_PROC_ENTRIES; i++) {
    if (!g_procs[i].in_use) {
      memset(&g_procs[i], 0, sizeof(g_procs[i]));
      g_procs[i].in_use = 1;
      return i + 1; /* handle = index+1 */
    }
  }
  return 0;
}
static ProcEnt *proc_get(int handle) {
  if (handle <= 0 || handle > MAX_PROC_ENTRIES)
    return NULL;
  ProcEnt *e = &g_procs[handle - 1];
  if (!e->in_use)
    return NULL;
  return e;
}
static void proc_free(int handle) {
  ProcEnt *e = proc_get(handle);
  if (!e)
    return;
#ifndef _WIN32
  if (e->fd > 0) {
    close(e->fd);
    e->fd = -1;
  }
#else
  if (e->hRead) {
    CloseHandle(e->hRead);
    e->hRead = NULL;
  }
  if (e->hWrite) {
    CloseHandle(e->hWrite);
    e->hWrite = NULL;
  }
  if (e->hThread) {
    CloseHandle(e->hThread);
    e->hThread = NULL;
  }
  if (e->hProcess) {
    CloseHandle(e->hProcess);
    e->hProcess = NULL;
  }
#endif
  memset(e, 0, sizeof(*e));
}

Value _bc_make_nil(void);
Value _bc_make_int(int64_t i);
Value _bc_make_float(double f);
Value _bc_make_string(const char *s, size_t len);
BcString *_bc_str_from_c(const char *s);
size_t _bc_str_len(const BcString *s);
const char *_bc_str_cstr(const BcString *s);

struct VM {
  const struct Bytecode *bc;
  struct Host *host;
  struct Policy *policy;
  struct Value stack[BCVM_MAX_STACK];
  int sp;
  struct Value globals[BCVM_MAX_GLOBALS];
  const uint8_t *ip;
  const uint8_t *code_end;
};

typedef struct SocketEntry {
  int in_use;
  sock_t s;
} SocketEntry;

struct Host {
  SocketEntry sockets[BCVM_MAX_SOCKETS];
};

Host *host_create(void) {
  Host *h = (Host *)calloc(1, sizeof(Host));
  platform_init();
  return h;
}
void host_destroy(Host *h) {
  if (!h)
    return;
  for (int i = 0; i < BCVM_MAX_SOCKETS; i++) {
    if (h->sockets[i].in_use) {
      net_close(h->sockets[i].s);
      h->sockets[i].in_use = 0;
    }
  }
  platform_shutdown();
  free(h);
}

static int sock_alloc(Host *h) {
  for (int i = 0; i < BCVM_MAX_SOCKETS; i++) {
    if (!h->sockets[i].in_use) {
      h->sockets[i].in_use = 1;
      return i;
    }
  }
  return -1;
}
static int sock_store(Host *h, sock_t s) {
  int idx = sock_alloc(h);
  if (idx < 0)
    return -1;
  h->sockets[idx].s = s;
  return idx;
}
static int sock_get(Host *h, int idx, sock_t *out) {
  if (idx < 0 || idx >= BCVM_MAX_SOCKETS)
    return -1;
  if (!h->sockets[idx].in_use)
    return -1;
  *out = h->sockets[idx].s;
  return 0;
}
static void sock_free(Host *h, int idx) {
  if (idx < 0 || idx >= BCVM_MAX_SOCKETS)
    return;
  if (h->sockets[idx].in_use) {
    net_close(h->sockets[idx].s);
    h->sockets[idx].in_use = 0;
  }
}

static int pop_args(struct VM *vm, int argc, struct Value *out) {
  if (argc > vm->sp)
    return -1;
  for (int i = argc - 1; i >= 0; i--) {
    out[i] = vm->stack[--vm->sp];
  }
  return 0;
}

int push_val(struct VM *vm, struct Value v) {
  if (vm->sp >= BCVM_MAX_STACK)
    return -1;
  vm->stack[vm->sp++] = v;
  return 0;
}

static int host_print(struct VM *vm, int argc, struct Value *args) {
  for (int i = 0; i < argc; i++) {
    switch (args[i].type) {
    case VAL_STRING:
      printf("%s", _bc_str_cstr(args[i].as.s));
      break;
    case VAL_INT:
      printf("%lld", (long long)args[i].as.i);
      break;
    case VAL_FLOAT:
      printf("%.9g", args[i].as.f);
      break;
    case VAL_BOOL:
      printf(args[i].as.b ? "true" : "false");
      break;
    case VAL_NIL:
      printf("nil");
      break;
    default:
      printf("?");
    }
    if (i + 1 < argc)
      printf(" ");
  }
  printf("\n");
  return 0;
}

static int host_strlen_fn(struct VM *vm, int argc, struct Value *args) {
  if (argc != 1 || args[0].type != VAL_STRING)
    return -1;
  return push_val(vm, _bc_make_int((int64_t)_bc_str_len(args[0].as.s)));
}

#ifdef _WIN32
#define STRCASECMP _stricmp
#else
#define STRCASECMP strcasecmp
#endif

static int host_sleep_ms(struct VM *vm, int argc, struct Value *args) {
  if (argc != 1 || (args[0].type != VAL_INT))
    return -1;
  platform_sleep_ms((int)args[0].as.i);
  return 0;
}

static int host_time_ms(struct VM *vm, int argc, struct Value *args) {
  int64_t ms = platform_time_ms();
  return push_val(vm, _bc_make_int(ms));
}

static int check_policy_process(struct VM *vm) {
  if (!vm->policy || !vm->policy->allow_process) {
    fprintf(stderr, "[policy] process execution disabled\n");
    return -1;
  }
  return 0;
}
static int check_policy_network(struct VM *vm) {
  if (!vm->policy || !vm->policy->allow_network) {
    fprintf(stderr, "[policy] network disabled\n");
    return -1;
  }
  return 0;
}
static int enforce_loopback_only(struct VM *vm, const char *host) {
  if (!vm->policy)
    return 0;
  if (!vm->policy->restrict_loopback_only)
    return 0;
  if (STRCASECMP(host, "127.0.0.1") == 0 || STRCASECMP(host, "::1") == 0)
    return 0;
  fprintf(stderr, "[policy] network restricted to loopback\n");
  return -1;
}

static int host_proc_exec(struct VM *vm, int argc, struct Value *args) {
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

static int host_net_connect(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return -1;
  if (argc != 2 || args[0].type != VAL_STRING || args[1].type != VAL_STRING)
    return -1;
  const char *host = _bc_str_cstr(args[0].as.s);
  const char *port = _bc_str_cstr(args[1].as.s);
  if (enforce_loopback_only(vm, host) != 0)
    return -1;
  sock_t s;
  if (net_connect(host, port, &s) != 0)
    return -1;
  int idx = sock_store(vm->host, s);
  if (idx < 0) {
    net_close(s);
    return -1;
  }
  return push_val(vm, _bc_make_int(idx));
}

static int host_net_send(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return -1;
  if (argc != 2 || args[0].type != VAL_INT || args[1].type != VAL_STRING)
    return -1;
  int idx = (int)args[0].as.i;
  sock_t s;
  if (sock_get(vm->host, idx, &s) != 0)
    return -1;
  int sent = 0;
  int rc =
      net_send(s, _bc_str_cstr(args[1].as.s), _bc_str_len(args[1].as.s), &sent);
  if (rc != 0)
    return -1;
  return push_val(vm, _bc_make_int(sent));
}

static int host_net_recv(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return -1;
  if (argc != 2 || args[0].type != VAL_INT || args[1].type != VAL_INT)
    return -1;
  int idx = (int)args[0].as.i;
  int maxlen = (int)args[1].as.i;
  if (maxlen <= 0 || maxlen > 1 << 20)
    return -1;
  sock_t s;
  if (sock_get(vm->host, idx, &s) != 0)
    return -1;
  char *buf = (char *)calloc((size_t)maxlen + 1, 1);
  if (!buf)
    return -1;
  int recvd = 0;
  int rc = net_recv(s, buf, (size_t)maxlen, &recvd);
  if (rc != 0) {
    free(buf);
    return -1;
  }
  Value v = _bc_make_string(buf, (size_t)recvd);
  free(buf);
  return push_val(vm, v);
}

static int host_net_close(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return -1;
  if (argc != 1 || args[0].type != VAL_INT)
    return -1;
  int idx = (int)args[0].as.i;
  sock_free(vm->host, idx);
  return 0;
}

static int host_net_listen(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return -1;
  if (argc < 2)
    return -1;
  const char *host = "127.0.0.1";
  const char *port = NULL;
  if (argc == 2) {
    if (args[0].type != VAL_STRING || args[1].type != VAL_STRING)
      return -1;
    host = _bc_str_cstr(args[0].as.s);
    port = _bc_str_cstr(args[1].as.s);
  } else if (argc == 1) {
    if (args[0].type != VAL_STRING)
      return -1;
    port = _bc_str_cstr(args[0].as.s);
  } else {
    return -1;
  }
  if (enforce_loopback_only(vm, host) != 0)
    return -1;
  sock_t l;
  if (net_listen(host, port, 16, &l) != 0)
    return -1;
  int idx = sock_store(vm->host, l);
  if (idx < 0) {
    net_close(l);
    return -1;
  }
  return push_val(vm, _bc_make_int(idx));
}

static int host_net_accept(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return -1;
  if (argc != 1 || args[0].type != VAL_INT)
    return -1;
  int lidx = (int)args[0].as.i;
  sock_t l;
  if (sock_get(vm->host, lidx, &l) != 0)
    return -1;
  sock_t c;
  if (net_accept(l, &c) != 0)
    return -1;
  int cidx = sock_store(vm->host, c);
  if (cidx < 0) {
    net_close(c);
    return -1;
  }
  return push_val(vm, _bc_make_int(cidx));
}

/* -------- String helpers -------- */
static int host_str_find(struct VM *vm, int argc, struct Value *args) {
  if (argc != 2 || args[0].type != VAL_STRING || args[1].type != VAL_STRING)
    return -1;
  const char *hay = _bc_str_cstr(args[0].as.s);
  const char *needle = _bc_str_cstr(args[1].as.s);
  const char *p = strstr(hay, needle);
  long idx = p ? (long)(p - hay) : -1;
  return push_val(vm, _bc_make_int((int64_t)idx));
}

static char *str_replace_all(const char *hay, const char *needle,
                             const char *repl) {
  if (!hay || !needle || !*needle)
    return NULL;
  size_t hlen = strlen(hay), nlen = strlen(needle),
         rlen = repl ? strlen(repl) : 0;
  /* Count occurrences */
  size_t count = 0;
  const char *p = hay;
  while ((p = strstr(p, needle))) {
    count++;
    p += nlen;
  }
  size_t outlen = hlen + count * (rlen - nlen);
  char *out = (char *)malloc(outlen + 1);
  if (!out)
    return NULL;
  char *w = out;
  p = hay;
  const char *q;
  while ((q = strstr(p, needle))) {
    size_t pre = (size_t)(q - p);
    memcpy(w, p, pre);
    w += pre;
    if (rlen) {
      memcpy(w, repl, rlen);
      w += rlen;
    }
    p = q + nlen;
  }
  size_t tail = strlen(p);
  memcpy(w, p, tail);
  w += tail;
  *w = '\0';
  return out;
}

static int host_str_replace(struct VM *vm, int argc, struct Value *args) {
  if (argc != 3 || args[0].type != VAL_STRING || args[1].type != VAL_STRING ||
      args[2].type != VAL_STRING)
    return -1;
  const char *hay = _bc_str_cstr(args[0].as.s);
  const char *needle = _bc_str_cstr(args[1].as.s);
  const char *repl = _bc_str_cstr(args[2].as.s);
  char *out = str_replace_all(hay, needle, repl);
  if (!out)
    return -1;
  struct Value v = _bc_make_string(out, strlen(out));
  free(out);
  return push_val(vm, v);
}

#ifndef _WIN32
#include <regex.h>
#endif

static int host_re_match(struct VM *vm, int argc, struct Value *args) {
#ifndef _WIN32
  if (argc != 2 || args[0].type != VAL_STRING || args[1].type != VAL_STRING)
    return -1;
  regex_t re;
  int rc = regcomp(&re, _bc_str_cstr(args[0].as.s), REG_EXTENDED | REG_NOSUB);
  if (rc != 0)
    return -1;
  rc = regexec(&re, _bc_str_cstr(args[1].as.s), 0, NULL, 0);
  regfree(&re);
  return push_val(vm, _bc_make_int(rc == 0 ? 1 : 0));
#else
  /* No regex on Windows/MSVC in this minimal build */
  (void)vm;
  (void)argc;
  (void)args;
  fprintf(stderr, "[host] regex not available on this platform/build\n");
  return -1;
#endif
}

static int host_re_replace(struct VM *vm, int argc, struct Value *args) {
#ifndef _WIN32
  if (argc != 3 || args[0].type != VAL_STRING || args[1].type != VAL_STRING ||
      args[2].type != VAL_STRING)
    return -1;
  const char *pattern = _bc_str_cstr(args[0].as.s);
  const char *text = _bc_str_cstr(args[1].as.s);
  const char *repl = _bc_str_cstr(args[2].as.s);

  regex_t re;
  if (regcomp(&re, pattern, REG_EXTENDED) != 0)
    return -1;

  size_t text_len = strlen(text);
  size_t cap = text_len * 2 + 64;
  char *out = (char *)malloc(cap);
  if (!out) {
    regfree(&re);
    return -1;
  }
  size_t w = 0;

  const char *cur = text;
  regmatch_t m;
  while (regexec(&re, cur, 1, &m, 0) == 0) {
    /* append prefix */
    size_t pre = (size_t)m.rm_so;
    if (w + pre + 1 > cap) {
      cap = (cap + pre + 256) * 2;
      out = (char *)realloc(out, cap);
      if (!out) {
        regfree(&re);
        return -1;
      }
    }
    memcpy(out + w, cur, pre);
    w += pre;
    /* append replacement */
    size_t rl = strlen(repl);
    if (w + rl + 1 > cap) {
      cap = (cap + rl + 256) * 2;
      out = (char *)realloc(out, cap);
      if (!out) {
        regfree(&re);
        return -1;
      }
    }
    memcpy(out + w, repl, rl);
    w += rl;
    cur += m.rm_eo;
  }
  /* append tail */
  size_t tail = strlen(cur);
  if (w + tail + 1 > cap) {
    cap = w + tail + 1;
    out = (char *)realloc(out, cap);
    if (!out) {
      regfree(&re);
      return -1;
    }
  }
  memcpy(out + w, cur, tail);
  w += tail;
  out[w] = '\0';
  regfree(&re);

  struct Value v = _bc_make_string(out, w);
  free(out);
  return push_val(vm, v);
#else
  (void)vm;
  (void)argc;
  (void)args;
  fprintf(stderr,
          "[host] regex replace not available on this platform/build\n");
  return -1;
#endif
}

/* -------- File I/O with policy -------- */
static int check_policy_fs(struct VM *vm) {
  if (!vm->policy || !vm->policy->allow_fs) {
    fprintf(stderr, "[policy] file I/O disabled\n");
    return -1;
  }
  return 0;
}

static int path_allowed(struct VM *vm, const char *path) {
  if (!vm->policy || !vm->policy->fs_root || !*vm->policy->fs_root)
    return 0; /* no root -> allow */
  char real[4096], root[4096];
  if (platform_realpath(path, real, sizeof(real)) != 0)
    return -1;
  if (platform_realpath(vm->policy->fs_root, root, sizeof(root)) != 0)
    return -1;
#ifdef _WIN32
  /* Case-insensitive compare on Windows */
  for (char *p = root; *p; ++p)
    if (*p == '\\')
      *p = '/';
  for (char *p = real; *p; ++p)
    if (*p == '\\')
      *p = '/';
  /* lower */
  for (char *p = root; *p; ++p)
    *p = (char)tolower((unsigned char)*p);
  for (char *p = real; *p; ++p)
    *p = (char)tolower((unsigned char)*p);
#endif
  size_t rl = strlen(root);
  if (strncmp(real, root, rl) == 0)
    return 0;
  fprintf(stderr, "[policy] path outside FS_ROOT\n");
  return -1;
}

static int host_file_read(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_fs(vm) != 0)
    return -1;
  if (argc != 1 || args[0].type != VAL_STRING)
    return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0)
    return -1;
  FILE *f = fopen(path, "rb");
  if (!f)
    return -1;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (sz < 0 || sz > (1 << 20)) {
    fclose(f);
    return -1;
  } /* limit 1MB */
  char *buf = (char *)malloc((size_t)sz + 1);
  if (!buf) {
    fclose(f);
    return -1;
  }
  size_t rd = fread(buf, 1, (size_t)sz, f);
  fclose(f);
  buf[rd] = '\0';
  struct Value v = _bc_make_string(buf, rd);
  free(buf);
  return push_val(vm, v);
}

static int host_file_write(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_fs(vm) != 0)
    return -1;
  if (argc != 2 || args[0].type != VAL_STRING || args[1].type != VAL_STRING)
    return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  const char *data = _bc_str_cstr(args[1].as.s);
  if (path_allowed(vm, path) != 0)
    return -1;
  FILE *f = fopen(path, "wb");
  if (!f)
    return -1;
  size_t len = strlen(data);
  size_t wr = fwrite(data, 1, len, f);
  fclose(f);
  return push_val(vm, _bc_make_int((int64_t)wr));
}

/* --- File helpers --- */
static int host_file_create(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_fs(vm) != 0)
    return -1;
  if (argc != 1 || args[0].type != VAL_STRING)
    return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0)
    return -1;
  FILE *f = fopen(path, "wb");
  if (!f)
    return -1;
  fclose(f);
  return push_val(vm, _bc_make_int(1));
}
static int host_file_exists(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_fs(vm) != 0)
    return -1;
  if (argc != 1 || args[0].type != VAL_STRING)
    return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0)
    return -1;
#ifdef _WIN32
  DWORD attr = GetFileAttributesA(path);
  int ok = (attr != INVALID_FILE_ATTRIBUTES);
#else
  int ok = (access(path, F_OK) == 0);
#endif
  return push_val(vm, _bc_make_int(ok ? 1 : 0));
}
static int host_file_stat(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_fs(vm) != 0)
    return -1;
  if (argc != 1 || args[0].type != VAL_STRING)
    return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0)
    return -1;
#ifdef _WIN32
  WIN32_FILE_ATTRIBUTE_DATA fad;
  if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad))
    return -1;
  LARGE_INTEGER sz;
  sz.HighPart = fad.nFileSizeHigh;
  sz.LowPart = fad.nFileSizeLow;
  int is_dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
  char buf[256];
  int n = snprintf(buf, sizeof(buf), "{\"size\":%lld,\"is_dir\":%d}",
                   (long long)sz.QuadPart, is_dir);
  if (n < 0)
    return -1;
  struct Value v = _bc_make_string(buf, (size_t)n);
  return push_val(vm, v);
#else
  struct stat st;
  if (stat(path, &st) != 0)
    return -1;
  int is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
  char buf[256];
  int n = snprintf(
      buf, sizeof(buf),
      "{\"size\":%lld,\"is_dir\":%d,\"mode\":%o,\"uid\":%u,\"gid\":%u}",
      (long long)st.st_size, is_dir, st.st_mode, (unsigned)st.st_uid,
      (unsigned)st.st_gid);
  if (n < 0)
    return -1;
  struct Value v = _bc_make_string(buf, (size_t)n);
  return push_val(vm, v);
#endif
}
static int host_disk_info(struct VM *vm, int argc, struct Value *args) {
  const char *path = NULL;
  if (argc >= 1 && args[0].type == VAL_STRING)
    path = _bc_str_cstr(args[0].as.s);
  if (!path)
    path =
#ifdef _WIN32
        "C:\\";
#else
        "/";
#endif
#ifdef _WIN32
  ULARGE_INTEGER freeBytesAvailable, totalNumberOfBytes, totalNumberOfFreeBytes;
  if (!GetDiskFreeSpaceExA(path, &freeBytesAvailable, &totalNumberOfBytes,
                           &totalNumberOfFreeBytes))
    return -1;
  char buf[256];
  int n = snprintf(buf, sizeof(buf),
                   "{\"total\":%llu,\"free\":%llu,\"avail\":%llu}",
                   (unsigned long long)totalNumberOfBytes.QuadPart,
                   (unsigned long long)totalNumberOfFreeBytes.QuadPart,
                   (unsigned long long)freeBytesAvailable.QuadPart);
  if (n < 0)
    return -1;
  struct Value v = _bc_make_string(buf, (size_t)n);
  return push_val(vm, v);
#else
  struct statvfs sv;
  if (statvfs(path, &sv) != 0)
    return -1;
  unsigned long long total = (unsigned long long)sv.f_frsize * sv.f_blocks;
  unsigned long long freeb = (unsigned long long)sv.f_frsize * sv.f_bfree;
  unsigned long long avail = (unsigned long long)sv.f_frsize * sv.f_bavail;
  char buf[256];
  int n = snprintf(buf, sizeof(buf),
                   "{\"total\":%llu,\"free\":%llu,\"avail\":%llu}", total,
                   freeb, avail);
  if (n < 0)
    return -1;
  struct Value v = _bc_make_string(buf, (size_t)n);
  return push_val(vm, v);
#endif
}

/* --- Process: capture and streaming --- */
static int host_proc_run_capture(struct VM *vm, int argc, struct Value *args) {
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

static int host_proc_run_stream_open(struct VM *vm, int argc,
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
  ProcEnt *e = proc_get(handle);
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

static int host_proc_run_stream_read(struct VM *vm, int argc,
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
  ProcEnt *e = proc_get(handle);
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

static int host_proc_run_stream_close(struct VM *vm, int argc,
                                      struct Value *args) {
  if (argc < 1 || args[0].type != VAL_INT)
    return -1;
  int handle = (int)args[0].as.i;
  ProcEnt *e = proc_get(handle);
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

int host_call(Host *h, struct VM *vm, uint16_t id, uint8_t argc) {
  struct Value args[BCVM_MAX_HOSTCALL_ARGS] = {0};
  if (argc > BCVM_MAX_HOSTCALL_ARGS)
    return -1;
  if (argc && vm->sp < argc)
    return -1;
  /* Pop args */
  for (int i = argc - 1; i >= 0; i--) {
    args[i] = vm->stack[--vm->sp];
  }
  int rc = -1;
  switch (id) {
  case HOST_PRINT:
    rc = host_print(vm, argc, args);
    break;
  case HOST_STRLEN:
    rc = host_strlen_fn(vm, argc, args);
    break;
  case HOST_SLEEP_MS:
    rc = host_sleep_ms(vm, argc, args);
    break;
  case HOST_TIME_MS:
    rc = host_time_ms(vm, argc, args);
    break;
  case HOST_PROC_EXEC:
    rc = host_proc_exec(vm, argc, args);
    break;
  case HOST_PROC_RUN_CAPTURE:
    rc = host_proc_run_capture(vm, argc, args);
    break;
  case HOST_PROC_RUN_STREAM_OPEN:
    rc = host_proc_run_stream_open(vm, argc, args);
    break;
  case HOST_PROC_RUN_STREAM_READ:
    rc = host_proc_run_stream_read(vm, argc, args);
    break;
  case HOST_PROC_RUN_STREAM_CLOSE:
    rc = host_proc_run_stream_close(vm, argc, args);
    break;
  case HOST_NET_CONNECT:
    rc = host_net_connect(vm, argc, args);
    break;
  case HOST_NET_SEND:
    rc = host_net_send(vm, argc, args);
    break;
  case HOST_NET_RECV:
    rc = host_net_recv(vm, argc, args);
    break;
  case HOST_NET_CLOSE:
    rc = host_net_close(vm, argc, args);
    break;
  case HOST_NET_LISTEN:
    rc = host_net_listen(vm, argc, args);
    break;
  case HOST_NET_ACCEPT:
    rc = host_net_accept(vm, argc, args);
    break;
  case HOST_STR_FIND:
    rc = host_str_find(vm, argc, args);
    break;
  case HOST_STR_REPLACE:
    rc = host_str_replace(vm, argc, args);
    break;
  case HOST_RE_MATCH:
    rc = host_re_match(vm, argc, args);
    break;
  case HOST_RE_REPLACE:
    rc = host_re_replace(vm, argc, args);
    break;
  case HOST_FILE_READ:
    rc = host_file_read(vm, argc, args);
    break;
  case HOST_FILE_WRITE:
    rc = host_file_write(vm, argc, args);
    break;
  case HOST_FILE_CREATE:
    rc = host_file_create(vm, argc, args);
    break;
  case HOST_FILE_EXISTS:
    rc = host_file_exists(vm, argc, args);
    break;
  case HOST_FILE_STAT:
    rc = host_file_stat(vm, argc, args);
    break;
  case HOST_DISK_INFO:
    rc = host_disk_info(vm, argc, args);
    break;
  default:
    rc = -1;
  }
  if (rc == -1 && id >= HOST_FFI_LIB_OPEN && id <= HOST_PTR_POKE64) {
    rc = host_ffi_handle(vm, id, argc, args);
    printf("host ffi id %d return = %d\n", id, rc);
  }
  for (int i = 0; i < argc; i++) {
    value_free(&args[i]);
  }
  return rc;
}
