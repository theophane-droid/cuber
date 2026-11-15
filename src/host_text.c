/* hostcall layer: string and regex translators */

#include "host_internal.h"

int host_str_find(struct VM *vm, int argc, struct Value *args) {
  /* STR_FIND(haystack, needle[, from]) -> byte offset of first occurrence at
     or after `from`, or -1 when absent. `from` is optional (defaults to 0)
     and clamped into the haystack range. */
  if ((argc != 2 && argc != 3) || args[0].type != VAL_STRING || args[1].type != VAL_STRING)
    return -1;
  const char *hay = _bc_str_cstr(args[0].as.s);
  size_t hay_len = _bc_str_len(args[0].as.s);
  const char *needle = _bc_str_cstr(args[1].as.s);
  long from = 0;
  if (argc == 3) {
    if (args[2].type != VAL_INT) return -1;
    from = (long)args[2].as.i;
  }
  if (from < 0) from = 0;
  if ((size_t)from > hay_len) return push_val(vm, _bc_make_int((int64_t)-1));
  const char *p = strstr(hay + from, needle);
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

int host_str_replace(struct VM *vm, int argc, struct Value *args) {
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
int host_str_contains(struct VM *vm, int argc, struct Value *args) {
  (void)vm;
  if (argc != 2 || args[0].type != VAL_STRING || args[1].type != VAL_STRING)
    return -1;
  const char *hay = _bc_str_cstr(args[0].as.s);
  const char *needle = _bc_str_cstr(args[1].as.s);
  int64_t res = (strstr(hay, needle) != NULL) ? 1 : 0;
  return push_val(vm, _bc_make_int(res));
}

int host_str_startswith(struct VM *vm, int argc, struct Value *args) {
  (void)vm;
  if (argc != 2 || args[0].type != VAL_STRING || args[1].type != VAL_STRING)
    return -1;
  const char *s = _bc_str_cstr(args[0].as.s);
  const char *prefix = _bc_str_cstr(args[1].as.s);
  size_t ls = strlen(s), lp = strlen(prefix);
  int64_t res = (ls >= lp && strncmp(s, prefix, lp) == 0) ? 1 : 0;
  return push_val(vm, _bc_make_int(res));
}

int host_str_endswith(struct VM *vm, int argc, struct Value *args) {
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

int host_str_between(struct VM *vm, int argc, struct Value *args) {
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

int host_re_match(struct VM *vm, int argc, struct Value *args) {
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

int host_re_replace(struct VM *vm, int argc, struct Value *args) {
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

  /* Append slen bytes of src to out, growing exactly once when needed.
     On OOM the caller's buffer is freed here (realloc keeps the old block
     alive on failure), so the return is a clean hostcall error. */
#define RE_APPEND(src, slen)                                            \
  do {                                                                  \
    const char *_s = (src);                                             \
    size_t _n = (slen);                                                 \
    if (w + _n + 1 > cap) {                                             \
      size_t _ncap = (cap + _n + 256) * 2;                              \
      char *_nb = (char *)realloc(out, _ncap);                          \
      if (!_nb) { free(out); regfree(&re); return -1; }                 \
      out = _nb; cap = _ncap;                                           \
    }                                                                   \
    memcpy(out + w, _s, _n);                                             \
    w += _n;                                                            \
  } while (0)

  const char *cur = text;
  regmatch_t m;
  while (regexec(&re, cur, 1, &m, 0) == 0) {
    /* append prefix */
    size_t pre = (size_t)m.rm_so;
    RE_APPEND(cur, pre);
    /* append replacement */
    RE_APPEND(repl, strlen(repl));
    if (m.rm_eo == m.rm_so) {
      /* empty match (e.g. pattern "" or "a*"): the scan must still
         advance every iteration or the loop never ends. Copy the one
         byte the match consumed a position on and step past it; at the
         end of the text the loop stops with the tail append below. */
      if (cur[pre] == '\0')
        break;
      RE_APPEND(cur + pre, 1);
      cur += pre + 1;
    } else {
      cur += m.rm_eo;
    }
  }
  /* append tail */
  RE_APPEND(cur, strlen(cur) + 1);
  w--; /* the trailing NUL is not part of the string */
  regfree(&re);
#undef RE_APPEND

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
