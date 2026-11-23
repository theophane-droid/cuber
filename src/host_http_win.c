/* host_http_win.c: HTTP/HTTPS hostcall backend via WinHTTP (Windows only).
 *
 * Compiled in when BCVM_HAVE_WINHTTP is defined (CMake: BCVM_ENABLE_WINHTTP,
 * default ON for Windows builds without libcurl). Same contract as the
 * libcurl backend in host_net.c:
 *   - full URL (http:// or https://host[:port]/path[?query])
 *   - method string, optional raw body + "\n"-separated extra headers
 *   - on success returns 0 and hands out the status code and a
 *     heap response body the caller frees; on any failure returns -1
 *     with NULL body. Never crashes the VM.
 *
 * The insecure-TLS policy (allow_insecure_tls, default ON in lab posture,
 * mirrors the curl backend's CURLOPT_SSL_VERIFYPEER=0) maps to the WinHTTP
 * security flags IGNORE_UNKNOWN_CA | IGNORE_CERT_CN_INVALID |
 * IGNORE_CERT_DATE_INVALID set on the request handle before the send:
 * a self-signed / expired / mismatched server certificate is accepted.
 * With the policy OFF, WinHTTP/Schannel enforces normal verification.
 *
 * Documented divergences vs the curl backend (no impact on the beacon
 * profile, noted for honest parity review):
 *   - no default Content-Type on POST (the cube agent sends its own);
 *   - redirects use WinHTTP's default policy (follows, no https->http
 *     downgrade) instead of curl FOLLOWLOCATION.
 */

#include "host_internal.h"

#ifdef BCVM_HAVE_WINHTTP

#include <winhttp.h>

/* Discrete user agent: a plain browser UA (no product-specific build
   tags). Homebrew UAs ("cuber-vm/1.0") are the kind of string that makes
   an HTTPS beacon stand out in proxy logs. */
static const WCHAR kUserAgent[] =
    L"Mozilla/5.0 (Windows NT 10.0; Win64; x64)";

#define WH_MAX_HTTP 32u * 1024u * 1024u /* request + response sanity cap */

typedef struct WinHttpBuf {
  unsigned char *data;
  size_t len;
  size_t cap;
} WinHttpBuf;

static int whbuf_append(WinHttpBuf *b, const void *src, size_t n) {
  if (!n) return 0;
  if (b->len + n > b->cap) {
    size_t ncap = b->cap ? b->cap * 2 : 8192;
    while (ncap < b->len + n) ncap *= 2;
    unsigned char *nd = (unsigned char *)realloc(b->data, ncap);
    if (!nd) return -1;
    b->data = nd;
    b->cap = ncap;
  }
  memcpy(b->data + b->len, src, n);
  b->len += n;
  return 0;
}

/* UTF-8 -> UTF-16. Returns a malloc'd NUL-terminated string or NULL. */
static LPWSTR wh_utf8_to_wide(const char *s) {
  if (!s) return NULL;
  int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
  if (n <= 0) return NULL;
  LPWSTR w = (LPWSTR)malloc((size_t)n * sizeof(WCHAR));
  if (!w) return NULL;
  if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) {
    free(w);
    return NULL;
  }
  return w;
}

/* Join the "\n"-separated header lines into one wide "\r\n"-joined string
   for a single WinHttpAddRequestHeaders call. Returns malloc'd string, or
   NULL when there is no header to add (empty input / alloc failure). */
static LPWSTR wh_headers_to_wide(const char *extra_headers) {
  if (!extra_headers || !*extra_headers) return NULL;
  size_t cap = strlen(extra_headers) * 2 + 16;
  char *joined = (char *)malloc(cap);
  if (!joined) return NULL;
  size_t o = 0;
  const char *p = extra_headers;
  while (*p) {
    const char *line = p;
    while (*p && *p != '\n')
      p++;
    size_t len = (size_t)(p - line);
    if (len > 0 && line[len - 1] == '\r') len--;
    if (len > 0) {
      if (o && o + 2 < cap) {
        joined[o++] = '\r';
        joined[o++] = '\n';
      }
      if (o + len >= cap) {
        free(joined);
        return NULL;
      }
      memcpy(joined + o, line, len);
      o += len;
    }
    if (*p == '\n') p++;
  }
  LPWSTR w = NULL;
  if (o > 0) {
    int n = MultiByteToWideChar(CP_UTF8, 0, joined, (int)o, NULL, 0);
    if (n > 0) {
      w = (LPWSTR)malloc(((size_t)n + 1) * sizeof(WCHAR));
      if (w) {
        MultiByteToWideChar(CP_UTF8, 0, joined, (int)o, w, n);
        w[n] = 0;
      }
    }
  }
  free(joined);
  return w;
}

int http_simple_request_win(const char *method,
                            const char *url,
                            const unsigned char *body,
                            size_t body_len,
                            const char *extra_headers,
                            int insecure_tls,
                            long *status_out,
                            unsigned char **out_body,
                            size_t *out_len) {
  if (!method || !url || !status_out || !out_body || !out_len)
    return -1;
  if (body_len > WH_MAX_HTTP)
    return -1;

  /* --- split the URL: scheme://host[:port]/path[?query] --- */
  int is_https = 0;
  const char *p = NULL;
  if (strncmp(url, "http://", 7) == 0) {
    p = url + 7;
  } else if (strncmp(url, "https://", 8) == 0) {
    is_https = 1;
    p = url + 8;
  } else {
    return -1;
  }
  char host[256];
  const char *host_start = p;
  const char *at = strchr(p, '@');
  const char *slash = strchr(p, '/');
  if (at && (!slash || at < slash)) host_start = at + 1; /* skip user:pass@ */
  const char *host_end = host_start;
  while (*host_end && *host_end != ':' && *host_end != '/')
    host_end++;
  size_t host_len = (size_t)(host_end - host_start);
  if (host_len == 0 || host_len >= sizeof(host)) return -1;
  memcpy(host, host_start, host_len);
  host[host_len] = '\0';
  INTERNET_PORT port =
      is_https ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
  if (*host_end == ':') {
    const char *port_start = host_end + 1;
    const char *port_end = port_start;
    while (*port_end && *port_end != '/')
      port_end++;
    size_t plen = (size_t)(port_end - port_start);
    char portbuf[8];
    if (plen == 0 || plen >= sizeof(portbuf)) return -1;
    memcpy(portbuf, port_start, plen);
    portbuf[plen] = '\0';
    char *endp = NULL;
    unsigned long v = strtoul(portbuf, &endp, 10);
    if (!endp || *endp != '\0' || v == 0 || v > 0xFFFF) return -1;
    port = (INTERNET_PORT)v;
  }
  const char *path = strchr(p, '/');
  if (!path) path = "/"; /* WinHTTP wants an explicit root path */

  LPWSTR whost = wh_utf8_to_wide(host);
  LPWSTR wmethod = wh_utf8_to_wide(method);
  LPWSTR wpath = wh_utf8_to_wide(path);
  DWORD last_err = 0;
  int ret = -1; /* final rc, freed-and-returned below */
  WinHttpBuf buf = {0};
  long final_status = 0;

  HINTERNET hSession = NULL, hConnect = NULL, hRequest = NULL;
  if (!whost || !wmethod || !wpath)
    goto done;
  hSession = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSession)
    goto done;
  /* resolve 10 s / connect 10 s / send 10 s / receive 30 s */
  WinHttpSetTimeouts(hSession, 10000, 10000, 10000, 30000);
  hConnect = WinHttpConnect(hSession, whost, port, 0);
  if (!hConnect)
    goto done;
  hRequest = WinHttpOpenRequest(hConnect, wmethod, wpath, NULL,
                                WINHTTP_NO_REFERER,
                                WINHTTP_DEFAULT_ACCEPT_TYPES,
                                is_https ? WINHTTP_FLAG_SECURE : 0);
  if (!hRequest)
    goto done;

  if (is_https && insecure_tls) {
    /* Mirror of the curl backend's CURLOPT_SSL_VERIFYPEER=0 /
       CURLOPT_SSL_VERIFYHOST=0 for the insecure-TLS lab policy. */
    DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                  SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                  SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURITY_FLAGS, &flags,
                    sizeof(flags));
  }

  LPWSTR whdrs = wh_headers_to_wide(extra_headers);
  if (whdrs) {
    WinHttpAddRequestHeaders(hRequest, whdrs, (ULONG)-1L,
                             WINHTTP_ADDREQ_FLAG_ADD);
    free(whdrs);
  }

  BOOL ok = WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                               body_len ? (LPVOID)body : NULL,
                               (DWORD)body_len, (DWORD)body_len, 0);
  if (ok)
    ok = WinHttpReceiveResponse(hRequest, NULL);
  if (!ok)
    goto done;

  DWORD status = 0, sz = sizeof(status);
  if (!WinHttpQueryHeaders(hRequest,
                           WINHTTP_QUERY_STATUS_CODE |
                               WINHTTP_QUERY_FLAG_NUMBER,
                           NULL, &status, &sz, NULL))
    goto done;
  final_status = (long)status;

  for (;;) {
    unsigned char chunk[8192];
    DWORD fetched = 0;
    if (!WinHttpReadData(hRequest, chunk, sizeof(chunk), &fetched)) {
      free(buf.data);
      buf.data = NULL;
      buf.len = buf.cap = 0;
      goto done;
    }
    if (fetched == 0)
      break;
    if (whbuf_append(&buf, chunk, fetched) != 0 || buf.len > WH_MAX_HTTP) {
      free(buf.data);
      buf.data = NULL;
      buf.len = buf.cap = 0;
      goto done;
    }
  }
  ret = 0;

done:
  last_err = GetLastError();
  BCVM_DBG("http_win: %s %s -> rc=%d gle=%lu status=%ld len=%zu", method,
           url, ret, (unsigned long)last_err, final_status, buf.len);
  if (hRequest) WinHttpCloseHandle(hRequest);
  if (hConnect) WinHttpCloseHandle(hConnect);
  if (hSession) WinHttpCloseHandle(hSession);
  free(whost);
  free(wmethod);
  free(wpath);
  if (ret != 0) {
    free(buf.data);
    return -1;
  }
  *status_out = final_status;
  *out_body = buf.data;
  *out_len = buf.len;
  return 0;
}

#endif /* BCVM_HAVE_WINHTTP */
