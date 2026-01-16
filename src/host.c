
#include "host.h"
#include "bytecode.h"
#include "platform.h"
#include "policy.h"
#include "vm_internal.h"
#include "debug.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <curl/curl.h>
int push_val(struct VM *vm, struct Value v);
Value _bc_make_bytes(const void* data, size_t len);
Value _bc_make_string(const char* s, size_t len);
size_t _bc_bytes_len(const BcBytes* b);
const unsigned char* _bc_bytes_data(const BcBytes* b);
static int check_policy_network(struct VM *vm);
static int enforce_loopback_only(struct VM *vm, const char *host);
static int sock_get(Host *h, int idx, sock_t *out);

#ifdef _WIN32
#include <fileapi.h>
#include <processthreadsapi.h>
#include <windows.h>
#endif
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/statvfs.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#endif
#include <errno.h>
#include <fcntl.h>
extern char **environ;
/* from value.c */
/* --- Process streaming table --- */
#define MAX_PROC_ENTRIES 16
typedef struct ProcStreamEnt {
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
} ProcStreamEnt;

static ProcStreamEnt g_procs[MAX_PROC_ENTRIES];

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
static ProcStreamEnt *proc_get(int handle) {
  if (handle <= 0 || handle > MAX_PROC_ENTRIES)
    return NULL;
  ProcStreamEnt *e = &g_procs[handle - 1];
  if (!e->in_use)
    return NULL;
  return e;
}
static void proc_free(int handle) {
  ProcStreamEnt *e = proc_get(handle);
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

typedef struct SocketEntry {
  int in_use;
  sock_t s;
} SocketEntry;

#define BCVM_MAX_WS 16
typedef struct WsEntry {
  int in_use;
  sock_t s;
} WsEntry;

struct Host {
  SocketEntry sockets[BCVM_MAX_SOCKETS];
  uint64_t rng_state;
  WsEntry ws[BCVM_MAX_WS];
};

static uint64_t rng_next(Host *h) {
  uint64_t x = h->rng_state;
  if (x == 0) x = 0x9E3779B97F4A7C15ull;
  x ^= x >> 12;
  x ^= x << 25;
  x ^= x >> 27;
  h->rng_state = x;
  return x * 2685821657736338717ull;
}
typedef struct HttpBuf {
  unsigned char *data;
  size_t len;
  size_t cap;
} HttpBuf;

static size_t http_body_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
  size_t total = size * nmemb;
  if (!total) return 0;
  HttpBuf *b = (HttpBuf *)userdata;
  size_t need = b->len + total;
  if (need > b->cap) {
    size_t ncap = b->cap ? b->cap * 2 : 4096;
    if (ncap < need) ncap = need;
    unsigned char *nd = (unsigned char *)realloc(b->data, ncap);
    if (!nd) return 0;
    b->data = nd;
    b->cap = ncap;
  }
  memcpy(b->data + b->len, ptr, total);
  b->len += total;
  return total;
}

static int http_simple_request(const char *method,
                               const char *url,
                               const unsigned char *body,
                               size_t body_len,
                               const char *extra_headers,
                               int insecure_tls,
                               long *status_out,
                               unsigned char **out_body,
                               size_t *out_len) {
  CURL *curl = curl_easy_init();
  if (!curl) return -1;
  HttpBuf buf = {0};
  curl_easy_setopt(curl, CURLOPT_URL, url);
  if (insecure_tls) {
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
  }
  curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "mbc-vm/1.0");
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, http_body_cb);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, (void *)&buf);
  struct curl_slist *hdrs = NULL;
  if (extra_headers && *extra_headers) {
    const char *p = extra_headers;
    const char *line = p;
    while (*p) {
      if (*p == '\n') {
        size_t len = (size_t)(p - line);
        if (len > 0) {
          char *tmp = (char *)malloc(len + 1);
          if (!tmp) { curl_slist_free_all(hdrs); curl_easy_cleanup(curl); free(buf.data); return -1; }
          memcpy(tmp, line, len);
          tmp[len] = '\0';
          if (len > 0 && tmp[len-1] == '\r') tmp[len-1] = '\0';
          hdrs = curl_slist_append(hdrs, tmp);
          free(tmp);
        }
        p++;
        line = p;
      } else {
        p++;
      }
    }
    if (p != line) {
      size_t len = (size_t)(p - line);
      char *tmp = (char *)malloc(len + 1);
      if (!tmp) { curl_slist_free_all(hdrs); curl_easy_cleanup(curl); free(buf.data); return -1; }
      memcpy(tmp, line, len);
      tmp[len] = '\0';
      if (len > 0 && tmp[len-1] == '\r') tmp[len-1] = '\0';
      hdrs = curl_slist_append(hdrs, tmp);
      free(tmp);
    }
  }
  if (hdrs)
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
  if (body && body_len > 0) {
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, (const char *)body);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)body_len);
  }
  CURLcode res = curl_easy_perform(curl);
  long status = 0;
  if (res == CURLE_OK) {
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
  }
  curl_slist_free_all(hdrs);
  curl_easy_cleanup(curl);
  if (res != CURLE_OK) {
    free(buf.data);
    return -1;
  }
  *status_out = status;
  *out_body = buf.data;
  *out_len = buf.len;
  return 0;
}


static int host_random_int(struct VM *vm, int argc, struct Value *args) {
  if (argc != 2 || args[0].type != VAL_INT || args[1].type != VAL_INT)
    return -1;
  int64_t a = args[0].as.i;
  int64_t b = args[1].as.i;
  if (a > b) {
    int64_t tmp = a; a = b; b = tmp;
  }
  uint64_t span = (uint64_t)(b - a + 1);
  uint64_t r = rng_next(vm->host);
  int64_t v = (int64_t)(a + (r % span));
  return push_val(vm, _bc_make_int(v));
}

static int host_random_f01(struct VM *vm, int argc, struct Value *args) {
  (void)args;
  if (argc != 0)
    return -1;
  uint64_t r = rng_next(vm->host) >> 11; /* 53 bits */
  double d = (double)r / (double)(1ull << 53);
  return push_val(vm, _bc_make_float(d));
}

Host *host_create(void) {
  Host *h = (Host *)calloc(1, sizeof(Host));
  platform_init();
  if (!h) return NULL;
  h->rng_state = (uint64_t)platform_time_ms();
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
static int ws_alloc(Host *h) {
  for (int i = 0; i < BCVM_MAX_WS; i++) {
    if (!h->ws[i].in_use) {
      h->ws[i].in_use = 1;
      return i;
    }
  }
  return -1;
}

static int ws_get(Host *h, int idx, sock_t *out) {
  if (idx < 0 || idx >= BCVM_MAX_WS)
    return -1;
  if (!h->ws[idx].in_use)
    return -1;
  *out = h->ws[idx].s;
  return 0;
}

static void ws_free(Host *h, int idx) {
  if (idx < 0 || idx >= BCVM_MAX_WS)
    return;
  if (h->ws[idx].in_use) {
    net_close(h->ws[idx].s);
    h->ws[idx].in_use = 0;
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
    case VAL_BYTES:
      if (args[i].as.by && args[i].as.by->data && args[i].as.by->len) {
        fwrite(args[i].as.by->data, 1, args[i].as.by->len, stdout);
      }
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


static int ws_handshake(struct VM *vm, const char *url, sock_t *out_sock) {
  if (!url || !out_sock) return -1;
  const char *prefix = "ws://";
  size_t prelen = strlen(prefix);
  if (strncmp(url, prefix, prelen) != 0)
    return -1;
  const char *p = url + prelen;
  const char *host_start = p;
  while (*p && *p != ':' && *p != '/')
    p++;
  size_t host_len = (size_t)(p - host_start);
  if (host_len == 0 || host_len >= 256)
    return -1;
  char host[256];
  memcpy(host, host_start, host_len);
  host[host_len] = '\0';
  if (enforce_loopback_only(vm, host) != 0)
    return -1;
  char port[16];
  const char *path = "/";
  if (*p == ':') {
    p++;
    const char *port_start = p;
    while (*p && *p != '/')
      p++;
    size_t port_len = (size_t)(p - port_start);
    if (port_len == 0 || port_len >= sizeof(port))
      return -1;
    memcpy(port, port_start, port_len);
    port[port_len] = '\0';
  } else {
    strcpy(port, "80");
  }
  if (*p == '/') {
    path = p;
  }
  sock_t s;
  if (net_connect(host, port, &s) != 0)
    return -1;
  char req[1024];
  int n = snprintf(req, sizeof(req),
                   "GET %s HTTP/1.1\r\n"
                   "Host: %s:%s\r\n"
                   "Upgrade: websocket\r\n"
                   "Connection: Upgrade\r\n"
                   "Sec-WebSocket-Version: 13\r\n"
                   "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                   "\r\n",
                   path, host, port);
  if (n <= 0 || (size_t)n >= sizeof(req)) {
    net_close(s);
    return -1;
  }
  int sent = 0;
  if (net_send(s, req, (size_t)n, &sent) != 0) {
    net_close(s);
    return -1;
  }
  char buf[2048];
  int total = 0;
  for (;;) {
    int recvd = 0;
    if (net_recv(s, buf + total, sizeof(buf) - 1 - total, &recvd) != 0 || recvd <= 0) {
      net_close(s);
      return -1;
    }
    total += recvd;
    buf[total] = '\0';
    if (strstr(buf, "\r\n\r\n"))
      break;
    if (total >= (int)sizeof(buf) - 4) {
      net_close(s);
      return -1;
    }
  }
  if (strncmp(buf, "HTTP/1.1 101", 12) != 0 && strncmp(buf, "HTTP/1.0 101", 12) != 0) {
    net_close(s);
    return -1;
  }
  *out_sock = s;
  return 0;
}

static int ws_send_frame(Host *h, sock_t s, const unsigned char *data, size_t len, int opcode) {
  if (!data && len != 0) return -1;
  unsigned char hdr[14];
  size_t hlen = 0;
  hdr[0] = 0x80 | (opcode & 0x0F);
  uint32_t mask = (uint32_t)(rng_next(h) & 0xffffffffu);
  if (len <= 125) {
    hdr[1] = 0x80 | (unsigned char)len;
    hlen = 2;
  } else if (len <= 0xFFFF) {
    hdr[1] = 0x80 | 126;
    hdr[2] = (unsigned char)((len >> 8) & 0xff);
    hdr[3] = (unsigned char)(len & 0xff);
    hlen = 4;
  } else {
    hdr[1] = 0x80 | 127;
    for (int i = 0; i < 8; i++) {
      hdr[2 + i] = (unsigned char)((len >> (56 - 8 * i)) & 0xff);
    }
    hlen = 10;
  }
  hdr[hlen + 0] = (unsigned char)((mask >> 24) & 0xff);
  hdr[hlen + 1] = (unsigned char)((mask >> 16) & 0xff);
  hdr[hlen + 2] = (unsigned char)((mask >> 8) & 0xff);
  hdr[hlen + 3] = (unsigned char)(mask & 0xff);
  hlen += 4;
  unsigned char *buf = (unsigned char *)malloc(hlen + len);
  if (!buf) return -1;
  memcpy(buf, hdr, hlen);
  for (size_t i = 0; i < len; i++) {
    buf[hlen + i] = (unsigned char)(data[i] ^ ((unsigned char *)&mask)[i & 3]);
  }
  int sent = 0;
  int rc = net_send(s, (const char *)buf, hlen + len, &sent);
  free(buf);
  if (rc != 0) return -1;
  return 0;
}

static int ws_recv_exact(sock_t s, unsigned char *buf, size_t len) {
  size_t off = 0;
  while (off < len) {
    int recvd = 0;
    if (net_recv(s, (char *)buf + off, len - off, &recvd) != 0 || recvd <= 0)
      return -1;
    off += (size_t)recvd;
  }
  return 0;
}

static int ws_recv_frame(sock_t s, unsigned char **out_data, size_t *out_len, int *out_opcode) {
  unsigned char hdr[2];
  if (ws_recv_exact(s, hdr, 2) != 0)
    return -1;
  int fin = (hdr[0] & 0x80) != 0;
  int opcode = hdr[0] & 0x0F;
  int masked = (hdr[1] & 0x80) != 0;
  uint64_t len = (uint64_t)(hdr[1] & 0x7F);
  if (len == 126) {
    unsigned char ext[2];
    if (ws_recv_exact(s, ext, 2) != 0)
      return -1;
    len = ((uint64_t)ext[0] << 8) | (uint64_t)ext[1];
  } else if (len == 127) {
    unsigned char ext[8];
    if (ws_recv_exact(s, ext, 8) != 0)
      return -1;
    len = 0;
    for (int i = 0; i < 8; i++) {
      len = (len << 8) | (uint64_t)ext[i];
    }
  }
  if (len > 16 * 1024 * 1024)
    return -1;
  unsigned char mask[4] = {0,0,0,0};
  if (masked) {
    if (ws_recv_exact(s, mask, 4) != 0)
      return -1;
  }
  unsigned char *data = (unsigned char *)malloc((size_t)len);
  if (!data && len != 0)
    return -1;
  if (len > 0 && ws_recv_exact(s, data, (size_t)len) != 0) {
    free(data);
    return -1;
  }
  if (masked) {
    for (uint64_t i = 0; i < len; i++) {
      data[i] = (unsigned char)(data[i] ^ mask[i & 3]);
    }
  }
  (void)fin;
  *out_opcode = opcode;
  *out_data = data;
  *out_len = (size_t)len;
  return 0;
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


static int host_ws_connect(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return -1;
  if (argc != 1 || args[0].type != VAL_STRING)
    return -1;
  const char *url = _bc_str_cstr(args[0].as.s);
  sock_t s;
  if (ws_handshake(vm, url, &s) != 0)
    return -1;
  int idx = ws_alloc(vm->host);
  if (idx < 0) {
    net_close(s);
    return -1;
  }
  vm->host->ws[idx].s = s;
  return push_val(vm, _bc_make_int(idx));
}

static int host_ws_send(struct VM *vm, int argc, struct Value *args) {
  if (argc != 2 || args[0].type != VAL_INT)
    return -1;
  int idx = (int)args[0].as.i;
  sock_t s;
  if (ws_get(vm->host, idx, &s) != 0)
    return -1;
  const unsigned char *data = NULL;
  size_t len = 0;
  int opcode = 2; /* binary by default */
  if (args[1].type == VAL_STRING) {
    data = (const unsigned char *)_bc_str_cstr(args[1].as.s);
    len = _bc_str_len(args[1].as.s);
    opcode = 1;
  } else if (args[1].type == VAL_BYTES) {
    data = _bc_bytes_data(args[1].as.by);
    len = _bc_bytes_len(args[1].as.by);
    opcode = 2;
  } else {
    return -1;
  }
  if (ws_send_frame(vm->host, s, data, len, opcode) != 0)
    return -1;
  return push_val(vm, _bc_make_int((int64_t)len));
}

static int host_ws_recv(struct VM *vm, int argc, struct Value *args) {
  if (argc != 1 || args[0].type != VAL_INT)
    return -1;
  int idx = (int)args[0].as.i;
  sock_t s;
  if (ws_get(vm->host, idx, &s) != 0)
    return -1;
  unsigned char *data = NULL;
  size_t len = 0;
  int opcode = 0;
  if (ws_recv_frame(s, &data, &len, &opcode) != 0) {
    ws_free(vm->host, idx);
    return -1;
  }
  if (opcode == 8) { /* close */
    ws_free(vm->host, idx);
    free(data);
    /* empty bytes to signal closure */
    return push_val(vm, _bc_make_bytes(NULL, 0));
  }
  Value v = _bc_make_bytes(data, len);
  free(data);
  return push_val(vm, v);
}

static int host_ws_close(struct VM *vm, int argc, struct Value *args) {
  if (argc != 1 || args[0].type != VAL_INT)
    return -1;
  int idx = (int)args[0].as.i;
  ws_free(vm->host, idx);
  return 0;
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
static int host_str_contains(struct VM *vm, int argc, struct Value *args) {
  (void)vm;
  if (argc != 2 || args[0].type != VAL_STRING || args[1].type != VAL_STRING)
    return -1;
  const char *hay = _bc_str_cstr(args[0].as.s);
  const char *needle = _bc_str_cstr(args[1].as.s);
  int64_t res = (strstr(hay, needle) != NULL) ? 1 : 0;
  return push_val(vm, _bc_make_int(res));
}

static int host_str_startswith(struct VM *vm, int argc, struct Value *args) {
  (void)vm;
  if (argc != 2 || args[0].type != VAL_STRING || args[1].type != VAL_STRING)
    return -1;
  const char *s = _bc_str_cstr(args[0].as.s);
  const char *prefix = _bc_str_cstr(args[1].as.s);
  size_t ls = strlen(s), lp = strlen(prefix);
  int64_t res = (ls >= lp && strncmp(s, prefix, lp) == 0) ? 1 : 0;
  return push_val(vm, _bc_make_int(res));
}

static int host_str_endswith(struct VM *vm, int argc, struct Value *args) {
  (void)vm;
  if (argc != 2 || args[0].type != VAL_STRING || args[1].type != VAL_STRING)
    return -1;
  const char *s = _bc_str_cstr(args[0].as.s);
  const char *suffix = _bc_str_cstr(args[1].as.s);
  size_t ls = strlen(s), lp = strlen(suffix);
  int64_t res = 0;
  if (ls >= lp) {
    res = (strncmp(s + (ls - lp), suffix, lp) == 0) ? 1 : 0;
  }
  return push_val(vm, _bc_make_int(res));
}

static int host_str_between(struct VM *vm, int argc, struct Value *args) {
  (void)vm;
  if (argc != 3 || args[0].type != VAL_STRING ||
      args[1].type != VAL_STRING || args[2].type != VAL_STRING)
    return -1;
  const char *s = _bc_str_cstr(args[0].as.s);
  const char *l = _bc_str_cstr(args[1].as.s);
  const char *r = _bc_str_cstr(args[2].as.s);
  const char *p = strstr(s, l);
  if (!p) {
    return push_val(vm, _bc_make_string("", 0));
  }
  p += strlen(l);
  const char *q = strstr(p, r);
  size_t len = q ? (size_t)(q - p) : strlen(p);
  return push_val(vm, _bc_make_string(p, len));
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
  size_t cap = 4096, len = 0;
  unsigned char *buf = (unsigned char *)malloc(cap);
  if (!buf) {
    fclose(f);
    return -1;
  }
  for (;;) {
    size_t n = fread(buf + len, 1, cap - len, f);
    len += n;
    if (n == 0)
      break;
    if (len == cap) {
      size_t ncap = cap * 2;
      unsigned char *nb = (unsigned char *)realloc(buf, ncap);
      if (!nb) {
        free(buf);
        fclose(f);
        return -1;
      }
      buf = nb;
      cap = ncap;
    }
  }
  fclose(f);
  struct Value v = _bc_make_bytes(buf, len);
  free(buf);
  return push_val(vm, v);
}
 static int host_file_write(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_fs(vm) != 0)
    return -1;
  if (argc != 2 || args[0].type != VAL_STRING)
    return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0)
    return -1;
  const unsigned char *data = NULL;
  size_t len = 0;
  if (args[1].type == VAL_STRING) {
    data = (const unsigned char *)_bc_str_cstr(args[1].as.s);
    len = _bc_str_len(args[1].as.s);
  } else if (args[1].type == VAL_BYTES) {
    data = _bc_bytes_data(args[1].as.by);
    len = _bc_bytes_len(args[1].as.by);
  } else {
    return -1;
  }
  FILE *f = fopen(path, "wb");
  if (!f)
    return -1;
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
static int host_http_request(struct VM *vm, int argc, struct Value *args) {
  BCVM_DBG("HTTP_REQUEST argc=%d", argc);
  if (check_policy_network(vm) != 0)
    return -1;
  if (argc < 2 || argc > 4)
    return -1;
  if (args[0].type != VAL_STRING || args[1].type != VAL_STRING)
    return -1;
  const char *method = _bc_str_cstr(args[0].as.s);
  const char *url = _bc_str_cstr(args[1].as.s);
  const unsigned char *body = NULL;
  size_t body_len = 0;
  const char *extra = NULL;
  if (argc >= 3) {
    if (args[2].type == VAL_STRING) {
      body = (const unsigned char *)_bc_str_cstr(args[2].as.s);
      body_len = _bc_str_len(args[2].as.s);
    } else if (args[2].type == VAL_BYTES) {
      body = _bc_bytes_data(args[2].as.by);
      body_len = _bc_bytes_len(args[2].as.by);
    } else if (args[2].type != VAL_NIL) {
      return -1;
    }
  }
  if (argc == 4) {
    if (args[3].type != VAL_STRING)
      return -1;
    extra = _bc_str_cstr(args[3].as.s);
  }
  long status = 0;
  unsigned char *resp = NULL;
  size_t resp_len = 0;
  int insecure_tls = (vm->policy && vm->policy->allow_insecure_tls) ? 1 : 0;
  if (http_simple_request(method, url, body, body_len, extra, insecure_tls, &status, &resp, &resp_len) != 0) {
    if (resp) free(resp);
    return -1;
  }
  Value vbody = _bc_make_bytes(resp, resp_len);
  free(resp);
  if (push_val(vm, _bc_make_int(status)) != 0) {
    value_free(&vbody);
    return -1;
  }
  return push_val(vm, vbody);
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

static int host_proc_run_stream_close(struct VM *vm, int argc,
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


static int host_proc_import(struct VM *vm, int argc, struct Value *args) {
  BCVM_DBG("PROC_IMPORT argc=%d", argc);
  int err = 0;
  if (argc != 3) { err = BCERR_TYPE; goto done; }
  if (args[0].type != VAL_INT || args[1].type != VAL_INT) { err = BCERR_TYPE; goto done; }
  int64_t pid = args[0].as.i;
  int64_t pargc = args[1].as.i;
  if (pid < 0 || pid > 0xFFFF || pargc < 0 || pargc > 0xFF) { err = BCERR_PROC_BADARGS; goto done; }

  const uint8_t *buf = NULL;
  size_t len = 0;
  if (args[2].type == VAL_BYTES) {
    if (!args[2].as.by) { err = BCERR_TYPE; goto done; }
    buf = (const uint8_t *)args[2].as.by->data;
    len = args[2].as.by->len;
  } else if (args[2].type == VAL_STRING) {
    if (!args[2].as.s) { err = BCERR_TYPE; goto done; }
    buf = (const uint8_t *)args[2].as.s->data;
    len = args[2].as.s->len;
  } else {
    err = BCERR_TYPE; goto done;
  }

  if (vm_proc_import(vm, (uint16_t)pid, (uint8_t)pargc, buf, len) != 0) {
    err = vm->last_error ? vm->last_error : BCERR_PROC_IMPORT;
    goto done;
  }
  err = 0;

done:
  if (vm->sp >= BCVM_MAX_STACK) return -1;
  vm->stack[vm->sp++] = _bc_make_int(err);
  return 0;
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
  case HOST_RANDOM_INT:
    rc = host_random_int(vm, argc, args);
    break;
  case HOST_RANDOM_F01:
    rc = host_random_f01(vm, argc, args);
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
  case HOST_HTTP_REQUEST:
    rc = host_http_request(vm, argc, args);
    break;
  case HOST_PROC_IMPORT:
    rc = host_proc_import(vm, argc, args);
    break;
  case HOST_WS_CONNECT:
    rc = host_ws_connect(vm, argc, args);
    break;
  case HOST_WS_SEND:
    rc = host_ws_send(vm, argc, args);
    break;
  case HOST_WS_RECV:
    rc = host_ws_recv(vm, argc, args);
    break;
  case HOST_WS_CLOSE:
    rc = host_ws_close(vm, argc, args);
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
  case HOST_STR_CONTAINS:
    rc = host_str_contains(vm, argc, args);
    break;
  case HOST_STR_STARTSWITH:
    rc = host_str_startswith(vm, argc, args);
    break;
  case HOST_STR_ENDSWITH:
    rc = host_str_endswith(vm, argc, args);
    break;
  case HOST_STR_BETWEEN:
    rc = host_str_between(vm, argc, args);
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
    for (int i = 0; i < argc; i++) {
    value_free(&args[i]);
  }
  return rc;
}
