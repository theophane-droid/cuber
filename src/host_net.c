/* hostcall layer: NET, websockets and HTTP translators */

#include "host_internal.h"

#ifdef BCVM_HAVE_CURL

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
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "cuber-vm/1.0");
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

#endif /* BCVM_HAVE_CURL */



#define loopback_ipv4() "127.0.0.1"
#define loopback_ipv6() "::1"

static int enforce_loopback_only(struct VM *vm, const char *host) {
  if (!vm->policy)
    return 0;
  if (!vm->policy->restrict_loopback_only)
    return 0;
  /* Accept common loopback names/addresses. */
  if (STRCASECMP(host, loopback_ipv4()) == 0 || STRCASECMP(host, loopback_ipv6()) == 0 || STRCASECMP(host, "localhost") == 0)
    return 0;
  fprintf(stderr, "[policy] network restricted to loopback\n");
  return -1;
}

/* Per-connection Sec-WebSocket-Key (RFC 6455): 16 bytes of locally generated
   noise, base64-encoded. The nonce is randomized per handshake. */
static void ws_nonce_b64(char out[25]) {
  static const char tbl[65] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
#ifdef _WIN32
  uint64_t s = (uint64_t)platform_time_ms() ^ ((uint64_t)GetCurrentProcessId() << 32);
#else
  uint64_t s = (uint64_t)platform_time_ms() ^ ((uint64_t)getpid() << 32);
#endif
  if (!s) s = 0x9E3779B97F4A7C15ULL;
  uint8_t rnd[16];
  for (int i = 0; i < 16; i++) {
    s ^= s << 13; s ^= s >> 7; s ^= s << 17;
    rnd[i] = (uint8_t)(s >> 32);
  }
  int o = 0;
  for (int i = 0; i < 15; i += 3) {
    uint32_t v = ((uint32_t)rnd[i] << 16) | ((uint32_t)rnd[i+1] << 8) | rnd[i+2];
    out[o++] = tbl[(v >> 18) & 63]; out[o++] = tbl[(v >> 12) & 63];
    out[o++] = tbl[(v >> 6) & 63];  out[o++] = tbl[v & 63];
  }
  out[22] = '=';
  out[23] = '=';
  out[24] = '\0';
}


/* Extract host portion from http(s)://host[:port]/... (very small parser).
 * Returns 0 on success and writes host into out (NUL-terminated).
 */
static int url_extract_host(const char* url, char* out, size_t out_sz){
  if(!url||!out||out_sz<2) return -1;
  const char* p = NULL;
  if(strncmp(url,"http://",7)==0) p = url+7;
  else if(strncmp(url,"https://",8)==0) p = url+8;
  else return -1;
  const char* start = p;
  while(*p && *p!='/' && *p!=':' ) p++;
  size_t n = (size_t)(p-start);
  if(n==0 || n>=out_sz) return -1;
  memcpy(out,start,n);
  out[n]='\0';
  return 0;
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
  char ws_key[25];
  ws_nonce_b64(ws_key);
  char req[1024];
  int n = snprintf(req, sizeof(req),
                   "GET %s HTTP/1.1\r\n"
                   "Host: %s:%s\r\n"
                   "Upgrade: websocket\r\n"
                   "Connection: Upgrade\r\n"
                   "Sec-WebSocket-Version: 13\r\n"
                   "Sec-WebSocket-Key: %s\r\n"
                   "\r\n",
                   path, host, port, ws_key);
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

/* Extract host from http:// or https:// URL and enforce loopback-only policy.
   This is intentionally minimal (no userinfo/IPv6 brackets parsing beyond basics). */
static int enforce_loopback_only_http_url(struct VM* vm, const char* url) {
  if (!vm || !url) return -1;
  if (!vm->policy || !vm->policy->restrict_loopback_only) return 0;
  const char* p = NULL;
  if (strncmp(url, "http://", 7) == 0) p = url + 7;
  else if (strncmp(url, "https://", 8) == 0) p = url + 8;
  else return 0; /* non-http(s) scheme: leave to other code */

  /* Skip optional userinfo "user:pass@" */
  const char* host_start = p;
  const char* at = strchr(p, '@');
  const char* slash = strchr(p, '/');
  if (at && (!slash || at < slash)) host_start = at + 1;

  /* Host ends at ':' (port) or '/' */
  const char* end = host_start;
  while (*end && *end != ':' && *end != '/') end++;
  size_t host_len = (size_t)(end - host_start);
  if (host_len == 0 || host_len >= 256) return -1;
  char host[256];
  memcpy(host, host_start, host_len);
  host[host_len] = '\0';
  return enforce_loopback_only(vm, host);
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
int host_ws_connect(struct VM *vm, int argc, struct Value *args) {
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

int host_ws_send(struct VM *vm, int argc, struct Value *args) {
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

int host_ws_recv(struct VM *vm, int argc, struct Value *args) {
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

int host_ws_close(struct VM *vm, int argc, struct Value *args) {
  if (argc != 1 || args[0].type != VAL_INT)
    return -1;
  int idx = (int)args[0].as.i;
  ws_free(vm->host, idx);
  return 0;
}
int host_net_connect(struct VM *vm, int argc, struct Value *args) {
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

// Non-throwing variants: never signal BCERR_HOSTCALL.
// They return a sentinel value on failure.
//
// NET_CONNECT_TRY(host:str, port:str) -> int socket_idx or -1
int host_net_connect_try(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0) {
    return push_val(vm, _bc_make_int(-1));
  }
  if (argc != 2 || args[0].type != VAL_STRING || args[1].type != VAL_STRING) {
    return push_val(vm, _bc_make_int(-1));
  }
  const char *host = _bc_str_cstr(args[0].as.s);
  const char *port = _bc_str_cstr(args[1].as.s);
  if (enforce_loopback_only(vm, host) != 0) {
    return push_val(vm, _bc_make_int(-1));
  }
  sock_t s;
  if (net_connect(host, port, &s) != 0) {
    return push_val(vm, _bc_make_int(-1));
  }
  int idx = sock_store(vm->host, s);
  if (idx < 0) {
    net_close(s);
    return push_val(vm, _bc_make_int(-1));
  }
  return push_val(vm, _bc_make_int(idx));
}

int host_net_send(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return -1;
  if (argc != 2 || args[0].type != VAL_INT ||
      (args[1].type != VAL_STRING && args[1].type != VAL_BYTES))
    return -1;
  int idx = (int)args[0].as.i;
  sock_t s;
  if (sock_get(vm->host, idx, &s) != 0)
    return -1;
  const uint8_t *payload;
  size_t payload_len;
  if (args[1].type == VAL_BYTES){
    if (!args[1].as.by) payload = (const uint8_t*)"", payload_len = 0;
    else { payload = _bc_bytes_data(args[1].as.by); payload_len = _bc_bytes_len(args[1].as.by); }
  } else {
    payload = (const uint8_t*)_bc_str_cstr(args[1].as.s);
    payload_len = _bc_str_len(args[1].as.s);
  }
  int sent = 0;
  int rc = net_send(s, (const char*)payload, payload_len, &sent);
  if (rc != 0)
    return -1;
  return push_val(vm, _bc_make_int(sent));
}

// NET_SEND_TRY(sock:int, data:str) -> int bytes_sent or -1
int host_net_send_try(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return push_val(vm, _bc_make_int(-1));
  if (argc != 2 || args[0].type != VAL_INT ||
      (args[1].type != VAL_STRING && args[1].type != VAL_BYTES))
    return push_val(vm, _bc_make_int(-1));
  int idx = (int)args[0].as.i;
  sock_t s;
  if (sock_get(vm->host, idx, &s) != 0)
    return push_val(vm, _bc_make_int(-1));
  const uint8_t *payload;
  size_t payload_len;
  if (args[1].type == VAL_BYTES){
    if (!args[1].as.by) payload = (const uint8_t*)"", payload_len = 0;
    else { payload = _bc_bytes_data(args[1].as.by); payload_len = _bc_bytes_len(args[1].as.by); }
  } else {
    payload = (const uint8_t*)_bc_str_cstr(args[1].as.s);
    payload_len = _bc_str_len(args[1].as.s);
  }
  int sent = 0;
  int rc = net_send(s, (const char*)payload, payload_len, &sent);
  if (rc != 0)
    return push_val(vm, _bc_make_int(-1));
  return push_val(vm, _bc_make_int(sent));
}

int host_net_recv(struct VM *vm, int argc, struct Value *args) {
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

// NET_RECV_TRY(sock:int, maxlen:int) -> string data or "" on failure
int host_net_poll(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return push_val(vm, _bc_make_int(0));
  if (argc != 2 || args[0].type != VAL_INT || args[1].type != VAL_INT)
    return push_val(vm, _bc_make_int(0));
  int idx = (int)args[0].as.i;
  int timeout_ms = (int)args[1].as.i;
  if (timeout_ms < 0)
    timeout_ms = 0;
  sock_t sk;
  if (sock_get(vm->host, idx, &sk) != 0)
    return push_val(vm, _bc_make_int(0));
  int ready = net_poll_readable(sk, timeout_ms);
  return push_val(vm, _bc_make_int(ready == 1 ? 1 : 0));
}

int host_net_recv_try(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return push_val(vm, _bc_make_string("", 0));
  if (argc != 2 || args[0].type != VAL_INT || args[1].type != VAL_INT)
    return push_val(vm, _bc_make_string("", 0));
  int idx = (int)args[0].as.i;
  int maxlen = (int)args[1].as.i;
  if (maxlen <= 0 || maxlen > 1 << 20)
    return push_val(vm, _bc_make_string("", 0));
  sock_t s;
  if (sock_get(vm->host, idx, &s) != 0)
    return push_val(vm, _bc_make_string("", 0));
  char *buf = (char *)calloc((size_t)maxlen + 1, 1);
  if (!buf)
    return push_val(vm, _bc_make_string("", 0));
  int recvd = 0;
  int rc = net_recv(s, buf, (size_t)maxlen, &recvd);
  if (rc != 0) {
    free(buf);
    return push_val(vm, _bc_make_string("", 0));
  }
  Value v = _bc_make_string(buf, (size_t)recvd);
  free(buf);
  return push_val(vm, v);
}

int host_net_close(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return -1;
  if (argc != 1 || args[0].type != VAL_INT)
    return -1;
  int idx = (int)args[0].as.i;
  sock_free(vm->host, idx);
  return 0;
}

int host_net_listen(struct VM *vm, int argc, struct Value *args) {
  /* Non-throwing: failures push -1 (agent supervision loops must survive
     a busy port instead of crashing their polling procedure). */
  if (check_policy_network(vm) != 0)
    return push_val(vm, _bc_make_int(-1));
  if (argc < 2)
    return push_val(vm, _bc_make_int(-1));
  const char *host = loopback_ipv4();
  const char *port = NULL;
  if (argc == 2) {
    if (args[0].type != VAL_STRING || args[1].type != VAL_STRING)
      return push_val(vm, _bc_make_int(-1));
    host = _bc_str_cstr(args[0].as.s);
    port = _bc_str_cstr(args[1].as.s);
  } else if (argc == 1) {
    if (args[0].type != VAL_STRING)
      return push_val(vm, _bc_make_int(-1));
    port = _bc_str_cstr(args[0].as.s);
  } else {
    return push_val(vm, _bc_make_int(-1));
  }
  if (enforce_loopback_only(vm, host) != 0)
    return push_val(vm, _bc_make_int(-1));
  sock_t l;
  if (net_listen(host, port, 16, &l) != 0)
    return push_val(vm, _bc_make_int(-1));
  int idx = sock_store(vm->host, l);
  if (idx < 0) {
    net_close(l);
    return push_val(vm, _bc_make_int(-1));
  }
  return push_val(vm, _bc_make_int(idx));
}

int host_net_accept(struct VM *vm, int argc, struct Value *args) {
  /* Non-throwing since listeners are non-blocking: "no client pending"
     and real errors both push -1 (like the NET_*_TRY family). */
  if (check_policy_network(vm) != 0)
    return push_val(vm, _bc_make_int(-1));
  if (argc != 1 || args[0].type != VAL_INT)
    return push_val(vm, _bc_make_int(-1));
  int lidx = (int)args[0].as.i;
  if (lidx < 0)
    return push_val(vm, _bc_make_int(-1));
  sock_t l;
  if (sock_get(vm->host, lidx, &l) != 0)
    return push_val(vm, _bc_make_int(-1));
  sock_t c;
  if (net_accept(l, &c) != 0)
    return push_val(vm, _bc_make_int(-1));
  int cidx = sock_store(vm->host, c);
  if (cidx < 0) {
    net_close(c);
    return push_val(vm, _bc_make_int(-1));
  }
  return push_val(vm, _bc_make_int(cidx));
}

/* -------- String helpers -------- */
int host_http_request(struct VM *vm, int argc, struct Value *args) {
#if !defined(BCVM_HAVE_CURL) && !defined(BCVM_HAVE_WINHTTP)
  (void)vm; (void)argc; (void)args;
  /* HTTP hostcalls need a transport backend: libcurl (BCVM_ENABLE_CURL)
     or, on Windows, the native WinHTTP path (BCVM_ENABLE_WINHTTP). */
  return -1;
#else
  BCVM_DBG("HTTP_REQUEST argc=%d", argc);
  if (check_policy_network(vm) != 0)
    return -1;
  if (argc < 2 || argc > 4)
    return -1;
  if (args[0].type != VAL_STRING || args[1].type != VAL_STRING)
    return -1;
  const char *method = _bc_str_cstr(args[0].as.s);
  const char *url = _bc_str_cstr(args[1].as.s);
  if (enforce_loopback_only_http_url(vm, url) != 0)
    return -1;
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
  int hrc;
#if defined(BCVM_HAVE_CURL)
  hrc = http_simple_request(method, url, body, body_len, extra, insecure_tls,
                            &status, &resp, &resp_len);
#else /* BCVM_HAVE_WINHTTP */
  hrc = http_simple_request_win(method, url, body, body_len, extra,
                                insecure_tls, &status, &resp, &resp_len);
#endif
  if (hrc != 0) {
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
#endif
}


/* --- Process: capture and streaming --- */


// NET_RECV_BYTES_TRY(sock:int, maxlen:int) -> BYTES data (empty on failure)
// Binary counterpart of net.recv: raw network bytes without any string
// re-encoding, for wire protocols (SMB2/DCERPC) driven from bytecode.
int host_net_recv_bytes(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return push_val(vm, _bc_make_bytes(NULL, 0));
  if (argc != 2 || args[0].type != VAL_INT || args[1].type != VAL_INT)
    return push_val(vm, _bc_make_bytes(NULL, 0));
  int idx = (int)args[0].as.i;
  int maxlen = (int)args[1].as.i;
  if (maxlen <= 0 || maxlen > (1 << 20))
    return push_val(vm, _bc_make_bytes(NULL, 0));
  sock_t s;
  if (sock_get(vm->host, idx, &s) != 0)
    return push_val(vm, _bc_make_bytes(NULL, 0));
  uint8_t *buf = (uint8_t *)calloc((size_t)maxlen, 1);
  if (!buf)
    return push_val(vm, _bc_make_bytes(NULL, 0));
  int recvd = 0;
  int rc = net_recv(s, (char *)buf, (size_t)maxlen, &recvd);
  if (rc != 0) {
    free(buf);
    return push_val(vm, _bc_make_bytes(NULL, 0));
  }
  Value v = _bc_make_bytes(buf, (size_t)recvd);
  free(buf);
  return push_val(vm, v);
}
