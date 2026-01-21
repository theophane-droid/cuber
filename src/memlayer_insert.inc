
/* =============================
 * Bytes + Managed Memory Layer
 * =============================
 *
 * - BYTES are immutable from the VM perspective: any write returns a new BYTES value.
 * - MEM handles provide pointer-stable mutable blocks. VM can only get a pointer via MEM_PTR(handle).
 * - Scopes: MEM_SCOPE_PUSH/MEM_SCOPE_POP implement automatic lifetime management.
 */

/* value.c exports (not in headers) */
BcBytes* _bc_bytes_new_len(const void* data, size_t len);
BcBytes* _bc_bytes_concat(const BcBytes* a, const BcBytes* b);

static MemBlock* memblock_new(size_t len) {
  MemBlock* b = (MemBlock*)calloc(1, sizeof(MemBlock));
  if (!b) return NULL;
  b->data = (unsigned char*)calloc(len ? len : 1, 1);
  if (!b->data) { free(b); return NULL; }
  b->len = len;
  b->refcount = 1;
  return b;
}

static void memblock_incref(MemBlock* b) {
  if (b) b->refcount++;
}

static void memblock_decref(MemBlock* b) {
  if (!b) return;
  if (--b->refcount <= 0) {
    free(b->data);
    free(b);
  }
}

static int mem_alloc_slot(Host* h) {
  for (int i = 0; i < BCVM_MAX_MEM_HANDLES; i++) {
    if (!h->mem[i].in_use) {
      memset(&h->mem[i], 0, sizeof(h->mem[i]));
      h->mem[i].in_use = 1;
      return i + 1;
    }
  }
  return 0;
}

static MemHandleEnt* mem_get(Host* h, int handle) {
  if (!h) return NULL;
  if (handle <= 0 || handle > BCVM_MAX_MEM_HANDLES) return NULL;
  MemHandleEnt* e = &h->mem[handle - 1];
  if (!e->in_use || !e->blk) return NULL;
  return e;
}

static int mem_free_handle(Host* h, int handle) {
  MemHandleEnt* e = mem_get(h, handle);
  if (!e) return 0;
  memblock_decref(e->blk);
  memset(e, 0, sizeof(*e));
  return 1;
}

static Value bytes_clone_value(const BcBytes* src) {
  if (!src) return _bc_make_bytes(NULL, 0);
  return _bc_make_bytes(src->data, src->len);
}

static int read_le_u64(const unsigned char* p, size_t width, uint64_t* out) {
  if (!p || !out) return -1;
  if (width != 1 && width != 2 && width != 4 && width != 8) return -1;
  uint64_t v = 0;
  for (size_t i = 0; i < width; i++) v |= ((uint64_t)p[i]) << (8 * i);
  *out = v;
  return 0;
}

static int write_le_u64(unsigned char* p, size_t width, uint64_t v) {
  if (!p) return -1;
  if (width != 1 && width != 2 && width != 4 && width != 8) return -1;
  for (size_t i = 0; i < width; i++) p[i] = (unsigned char)((v >> (8 * i)) & 0xFF);
  return 0;
}

static int host_bytes_new(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_INT) return -1;
  int64_t n = args[0].as.i;
  if (n < 0 || n > (int64_t)(64 * 1024 * 1024)) return -1;
  BcBytes* b = _bc_bytes_new_len(NULL, (size_t)n);
  if (!b) return -1;
  Value v; v.type = VAL_BYTES; v.as.by = b;
  return push_val(vm, v);
}

static int host_bytes_len(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_BYTES) return -1;
  return push_val(vm, _bc_make_int((int64_t)_bc_bytes_len(args[0].as.by)));
}

static int host_bytes_slice(struct VM* vm, int argc, struct Value* args) {
  if (argc != 3 || args[0].type != VAL_BYTES || args[1].type != VAL_INT || args[2].type != VAL_INT) return -1;
  BcBytes* b = args[0].as.by;
  int64_t off = args[1].as.i;
  int64_t len = args[2].as.i;
  size_t blen = _bc_bytes_len(b);
  if (off < 0 || len < 0) return -1;
  if ((uint64_t)off > blen) return -1;
  if ((uint64_t)off + (uint64_t)len > blen) return -1;
  BcBytes* r = _bc_bytes_new_len(b->data + off, (size_t)len);
  if (!r) return -1;
  Value v; v.type = VAL_BYTES; v.as.by = r;
  return push_val(vm, v);
}

static int host_bytes_resize(struct VM* vm, int argc, struct Value* args) {
  if (argc != 2 || args[0].type != VAL_BYTES || args[1].type != VAL_INT) return -1;
  BcBytes* b = args[0].as.by;
  int64_t new_len_i = args[1].as.i;
  if (new_len_i < 0 || new_len_i > (int64_t)(64 * 1024 * 1024)) return -1;
  size_t new_len = (size_t)new_len_i;
  BcBytes* r = _bc_bytes_new_len(NULL, new_len);
  if (!r) return -1;
  size_t copy = _bc_bytes_len(b);
  if (copy > new_len) copy = new_len;
  if (copy) memcpy(r->data, b->data, copy);
  Value v; v.type = VAL_BYTES; v.as.by = r;
  return push_val(vm, v);
}

static int host_bytes_fill(struct VM* vm, int argc, struct Value* args) {
  if (argc != 4 || args[0].type != VAL_BYTES || args[1].type != VAL_INT || args[2].type != VAL_INT || args[3].type != VAL_INT) return -1;
  BcBytes* b = args[0].as.by;
  int64_t off = args[1].as.i;
  int64_t len = args[2].as.i;
  int64_t val = args[3].as.i;
  size_t blen = _bc_bytes_len(b);
  if (off < 0 || len < 0) return -1;
  if ((uint64_t)off + (uint64_t)len > blen) return -1;
  Value out = bytes_clone_value(b);
  if (!out.as.by) return -1;
  memset(out.as.by->data + off, (unsigned char)(val & 0xFF), (size_t)len);
  return push_val(vm, out);
}

static int host_bytes_copy(struct VM* vm, int argc, struct Value* args) {
  if (argc != 5) return -1;
  if (args[0].type != VAL_BYTES || args[1].type != VAL_INT || args[2].type != VAL_BYTES || args[3].type != VAL_INT || args[4].type != VAL_INT) return -1;
  BcBytes* dst = args[0].as.by;
  int64_t dst_off = args[1].as.i;
  BcBytes* src = args[2].as.by;
  int64_t src_off = args[3].as.i;
  int64_t len = args[4].as.i;
  if (dst_off < 0 || src_off < 0 || len < 0) return -1;
  size_t dst_len = _bc_bytes_len(dst);
  size_t src_len = _bc_bytes_len(src);
  if ((uint64_t)dst_off + (uint64_t)len > dst_len) return -1;
  if ((uint64_t)src_off + (uint64_t)len > src_len) return -1;
  Value out = bytes_clone_value(dst);
  if (!out.as.by) return -1;
  if (len) memcpy(out.as.by->data + dst_off, src->data + src_off, (size_t)len);
  return push_val(vm, out);
}

static int host_bytes_concat(struct VM* vm, int argc, struct Value* args) {
  if (argc != 2 || args[0].type != VAL_BYTES || args[1].type != VAL_BYTES) return -1;
  BcBytes* r = _bc_bytes_concat(args[0].as.by, args[1].as.by);
  if (!r) return -1;
  Value v; v.type = VAL_BYTES; v.as.by = r;
  return push_val(vm, v);
}

static int host_bytes_get_le(struct VM* vm, int argc, struct Value* args) {
  if (argc != 3 || args[0].type != VAL_BYTES || args[1].type != VAL_INT || args[2].type != VAL_INT) return -1;
  BcBytes* b = args[0].as.by;
  int64_t off = args[1].as.i;
  int64_t width = args[2].as.i;
  size_t blen = _bc_bytes_len(b);
  if (off < 0) return -1;
  if (width != 1 && width != 2 && width != 4 && width != 8) return -1;
  if ((uint64_t)off + (uint64_t)width > blen) return -1;
  uint64_t v = 0;
  if (read_le_u64(b->data + off, (size_t)width, &v) < 0) return -1;
  return push_val(vm, _bc_make_int((int64_t)v));
}

static int host_bytes_set_le(struct VM* vm, int argc, struct Value* args) {
  if (argc != 4 || args[0].type != VAL_BYTES || args[1].type != VAL_INT || args[2].type != VAL_INT || args[3].type != VAL_INT) return -1;
  BcBytes* b = args[0].as.by;
  int64_t off = args[1].as.i;
  int64_t width = args[2].as.i;
  uint64_t val = (uint64_t)args[3].as.i;
  size_t blen = _bc_bytes_len(b);
  if (off < 0) return -1;
  if (width != 1 && width != 2 && width != 4 && width != 8) return -1;
  if ((uint64_t)off + (uint64_t)width > blen) return -1;
  Value out = bytes_clone_value(b);
  if (!out.as.by) return -1;
  if (write_le_u64(out.as.by->data + off, (size_t)width, val) < 0) { value_free(&out); return -1; }
  return push_val(vm, out);
}

static int host_bytes_to_hex(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_BYTES) return -1;
  BcBytes* b = args[0].as.by;
  size_t n = _bc_bytes_len(b);
  static const char* hx = "0123456789abcdef";
  char* out = (char*)malloc(n * 2 + 1);
  if (!out) return -1;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = b->data[i];
    out[i*2] = hx[(c >> 4) & 0xF];
    out[i*2+1] = hx[c & 0xF];
  }
  out[n*2] = '\0';
  Value v = _bc_make_string(out, n * 2);
  free(out);
  return push_val(vm, v);
}

static int hex_val(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

static int host_bytes_from_hex(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_STRING) return -1;
  const char* s = _bc_str_cstr(args[0].as.s);
  size_t slen = _bc_str_len(args[0].as.s);
  /* allow spaces */
  char* tmp = (char*)malloc(slen + 1);
  if (!tmp) return -1;
  size_t tlen = 0;
  for (size_t i = 0; i < slen; i++) {
    if (isspace((unsigned char)s[i])) continue;
    tmp[tlen++] = s[i];
  }
  if (tlen % 2 != 0) { free(tmp); return -1; }
  BcBytes* b = _bc_bytes_new_len(NULL, tlen / 2);
  if (!b) { free(tmp); return -1; }
  for (size_t i = 0; i < tlen; i += 2) {
    int hi = hex_val(tmp[i]);
    int lo = hex_val(tmp[i+1]);
    if (hi < 0 || lo < 0) { free(tmp); Value v; v.type=VAL_BYTES; v.as.by=b; value_free(&v); return -1; }
    b->data[i/2] = (unsigned char)((hi<<4) | lo);
  }
  free(tmp);
  Value v; v.type = VAL_BYTES; v.as.by = b;
  return push_val(vm, v);
}

static int host_mem_scope_push(struct VM* vm, int argc, struct Value* args) {
  (void)args;
  if (argc != 0) return -1;
  vm->host->mem_scope += 1;
  return push_val(vm, _bc_make_int((int64_t)vm->host->mem_scope));
}

static int host_mem_scope_pop(struct VM* vm, int argc, struct Value* args) {
  (void)args;
  if (argc != 0) return -1;
  Host* h = vm->host;
  int depth = h->mem_scope;
  if (depth <= 0) return push_val(vm, _bc_make_int(0));
  int freed = 0;
  for (int i = 0; i < BCVM_MAX_MEM_HANDLES; i++) {
    MemHandleEnt* e = &h->mem[i];
    if (!e->in_use || !e->blk) continue;
    if (e->persistent) continue;
    if (e->scope == depth) {
      freed += mem_free_handle(h, i + 1);
    }
  }
  h->mem_scope -= 1;
  return push_val(vm, _bc_make_int((int64_t)freed));
}

static int host_mem_new(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_INT) return -1;
  int64_t n = args[0].as.i;
  if (n < 0 || n > (int64_t)(64 * 1024 * 1024)) return -1;
  Host* h = vm->host;
  int slot = mem_alloc_slot(h);
  if (!slot) return -1;
  MemBlock* b = memblock_new((size_t)n);
  if (!b) { mem_free_handle(h, slot); return -1; }
  MemHandleEnt* e = &h->mem[slot-1];
  e->blk = b;
  e->off = 0;
  e->len = (size_t)n;
  e->scope = h->mem_scope;
  e->persistent = 0;
  return push_val(vm, _bc_make_int((int64_t)slot));
}

static int host_mem_pin_impl(struct VM* vm, struct Value* args, int persistent) {
  BcBytes* by = args[0].as.by;
  Host* h = vm->host;
  int slot = mem_alloc_slot(h);
  if (!slot) return -1;
  size_t n = _bc_bytes_len(by);
  MemBlock* b = memblock_new(n);
  if (!b) { mem_free_handle(h, slot); return -1; }
  if (n) memcpy(b->data, by->data, n);
  MemHandleEnt* e = &h->mem[slot-1];
  e->blk = b;
  e->off = 0;
  e->len = n;
  e->scope = h->mem_scope;
  e->persistent = persistent ? 1 : 0;
  return push_val(vm, _bc_make_int((int64_t)slot));
}

static int host_mem_pin(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_BYTES) return -1;
  return host_mem_pin_impl(vm, args, 0);
}

static int host_mem_pin_persist(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_BYTES) return -1;
  return host_mem_pin_impl(vm, args, 1);
}

static int host_mem_unpin(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_INT) return -1;
  int handle = (int)args[0].as.i;
  int ok = mem_free_handle(vm->host, handle);
  return push_val(vm, _bc_make_int((int64_t)ok));
}

static int host_mem_ptr(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_INT) return -1;
  MemHandleEnt* e = mem_get(vm->host, (int)args[0].as.i);
  if (!e) return -1;
  uintptr_t p = (uintptr_t)(e->blk->data + e->off);
  return push_val(vm, _bc_make_int((int64_t)p));
}

static int host_mem_size(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_INT) return -1;
  MemHandleEnt* e = mem_get(vm->host, (int)args[0].as.i);
  if (!e) return -1;
  return push_val(vm, _bc_make_int((int64_t)e->len));
}

static int host_mem_slice(struct VM* vm, int argc, struct Value* args) {
  if (argc != 3 || args[0].type != VAL_INT || args[1].type != VAL_INT || args[2].type != VAL_INT) return -1;
  Host* h = vm->host;
  MemHandleEnt* src = mem_get(h, (int)args[0].as.i);
  if (!src) return -1;
  int64_t off = args[1].as.i;
  int64_t len = args[2].as.i;
  if (off < 0 || len < 0) return -1;
  if ((uint64_t)off + (uint64_t)len > src->len) return -1;
  int slot = mem_alloc_slot(h);
  if (!slot) return -1;
  MemHandleEnt* e = &h->mem[slot-1];
  e->blk = src->blk;
  memblock_incref(e->blk);
  e->off = src->off + (size_t)off;
  e->len = (size_t)len;
  e->persistent = 0;
  e->scope = h->mem_scope;
  return push_val(vm, _bc_make_int((int64_t)slot));
}

static int host_mem_to_bytes(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_INT) return -1;
  MemHandleEnt* e = mem_get(vm->host, (int)args[0].as.i);
  if (!e) return -1;
  Value v = _bc_make_bytes(e->blk->data + e->off, e->len);
  return push_val(vm, v);
}

static int host_mem_read(struct VM* vm, int argc, struct Value* args) {
  if (argc != 3 || args[0].type != VAL_INT || args[1].type != VAL_INT || args[2].type != VAL_INT) return -1;
  MemHandleEnt* e = mem_get(vm->host, (int)args[0].as.i);
  if (!e) return -1;
  int64_t off = args[1].as.i;
  int64_t len = args[2].as.i;
  if (off < 0 || len < 0) return -1;
  if ((uint64_t)off + (uint64_t)len > e->len) return -1;
  return push_val(vm, _bc_make_bytes(e->blk->data + e->off + (size_t)off, (size_t)len));
}

static int host_mem_write(struct VM* vm, int argc, struct Value* args) {
  if (argc != 3 || args[0].type != VAL_INT || args[1].type != VAL_INT || args[2].type != VAL_BYTES) return -1;
  MemHandleEnt* e = mem_get(vm->host, (int)args[0].as.i);
  if (!e) return -1;
  int64_t off = args[1].as.i;
  if (off < 0) return -1;
  BcBytes* src = args[2].as.by;
  size_t n = _bc_bytes_len(src);
  if ((uint64_t)off + (uint64_t)n > e->len) return -1;
  if (n) memcpy(e->blk->data + e->off + (size_t)off, src->data, n);
  return push_val(vm, _bc_make_int(0));
}

static int host_mem_get_le(struct VM* vm, int argc, struct Value* args) {
  if (argc != 3 || args[0].type != VAL_INT || args[1].type != VAL_INT || args[2].type != VAL_INT) return -1;
  MemHandleEnt* e = mem_get(vm->host, (int)args[0].as.i);
  if (!e) return -1;
  int64_t off = args[1].as.i;
  int64_t width = args[2].as.i;
  if (off < 0) return -1;
  if (width != 1 && width != 2 && width != 4 && width != 8) return -1;
  if ((uint64_t)off + (uint64_t)width > e->len) return -1;
  uint64_t v = 0;
  if (read_le_u64(e->blk->data + e->off + (size_t)off, (size_t)width, &v) < 0) return -1;
  return push_val(vm, _bc_make_int((int64_t)v));
}

static int host_mem_set_le(struct VM* vm, int argc, struct Value* args) {
  if (argc != 4 || args[0].type != VAL_INT || args[1].type != VAL_INT || args[2].type != VAL_INT || args[3].type != VAL_INT) return -1;
  MemHandleEnt* e = mem_get(vm->host, (int)args[0].as.i);
  if (!e) return -1;
  int64_t off = args[1].as.i;
  int64_t width = args[2].as.i;
  uint64_t val = (uint64_t)args[3].as.i;
  if (off < 0) return -1;
  if (width != 1 && width != 2 && width != 4 && width != 8) return -1;
  if ((uint64_t)off + (uint64_t)width > e->len) return -1;
  if (write_le_u64(e->blk->data + e->off + (size_t)off, (size_t)width, val) < 0) return -1;
  return push_val(vm, _bc_make_int(0));
}

static int host_mem_promote(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_INT) return -1;
  MemHandleEnt* e = mem_get(vm->host, (int)args[0].as.i);
  if (!e) return -1;
  if (e->persistent) return push_val(vm, _bc_make_int(0));
  if (e->scope > 0) e->scope -= 1;
  return push_val(vm, _bc_make_int(0));
}

/* ---- UTF-8 <-> UTF-16LE helpers (minimal, replacement for invalid sequences) ---- */

static uint32_t utf8_decode_one(const unsigned char* s, size_t len, size_t* adv) {
  if (!len) { *adv = 0; return 0; }
  unsigned char c = s[0];
  if (c < 0x80) { *adv = 1; return c; }
  if ((c & 0xE0) == 0xC0 && len >= 2) {
    uint32_t cp = ((uint32_t)(c & 0x1F) << 6) | (uint32_t)(s[1] & 0x3F);
    if (cp >= 0x80) { *adv = 2; return cp; }
  } else if ((c & 0xF0) == 0xE0 && len >= 3) {
    uint32_t cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (uint32_t)(s[2] & 0x3F);
    if (cp >= 0x800 && (cp < 0xD800 || cp > 0xDFFF)) { *adv = 3; return cp; }
  } else if ((c & 0xF8) == 0xF0 && len >= 4) {
    uint32_t cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) | ((uint32_t)(s[2] & 0x3F) << 6) | (uint32_t)(s[3] & 0x3F);
    if (cp >= 0x10000 && cp <= 0x10FFFF) { *adv = 4; return cp; }
  }
  *adv = 1;
  return 0xFFFD;
}

static int host_str_to_cstrz(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_STRING) return -1;
  const char* s = _bc_str_cstr(args[0].as.s);
  size_t n = _bc_str_len(args[0].as.s);
  BcBytes* b = _bc_bytes_new_len(NULL, n + 1);
  if (!b) return -1;
  if (n) memcpy(b->data, s, n);
  b->data[n] = 0;
  Value v; v.type = VAL_BYTES; v.as.by = b;
  return push_val(vm, v);
}

static int host_bytes_cstrz_to_str(struct VM* vm, int argc, struct Value* args) {
  if (argc != 2 || args[0].type != VAL_BYTES || args[1].type != VAL_INT) return -1;
  BcBytes* b = args[0].as.by;
  int64_t off = args[1].as.i;
  if (off < 0 || (uint64_t)off > _bc_bytes_len(b)) return -1;
  size_t i = (size_t)off;
  size_t n = _bc_bytes_len(b);
  size_t start = i;
  while (i < n && b->data[i] != 0) i++;
  size_t slen = i - start;
  return push_val(vm, _bc_make_string((const char*)(b->data + start), slen));
}

static int host_str_to_utf16lez(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_STRING) return -1;
  const unsigned char* s = (const unsigned char*)_bc_str_cstr(args[0].as.s);
  size_t slen = _bc_str_len(args[0].as.s);
  /* worst case: every utf8 byte becomes a u16 + terminator */
  size_t cap_u16 = slen + 2;
  BcBytes* out = _bc_bytes_new_len(NULL, cap_u16 * 2);
  if (!out) return -1;
  size_t o = 0;
  size_t i = 0;
  while (i < slen) {
    size_t adv = 0;
    uint32_t cp = utf8_decode_one(s + i, slen - i, &adv);
    if (adv == 0) break;
    i += adv;
    if (cp <= 0xFFFF) {
      uint16_t w = (uint16_t)cp;
      out->data[o++] = (unsigned char)(w & 0xFF);
      out->data[o++] = (unsigned char)((w >> 8) & 0xFF);
    } else {
      cp -= 0x10000;
      uint16_t hi = 0xD800 | (uint16_t)((cp >> 10) & 0x3FF);
      uint16_t lo = 0xDC00 | (uint16_t)(cp & 0x3FF);
      out->data[o++] = (unsigned char)(hi & 0xFF);
      out->data[o++] = (unsigned char)((hi >> 8) & 0xFF);
      out->data[o++] = (unsigned char)(lo & 0xFF);
      out->data[o++] = (unsigned char)((lo >> 8) & 0xFF);
    }
    if (o + 4 >= out->len) {
      /* grow */
      size_t nlen = out->len * 2;
      unsigned char* nd = (unsigned char*)realloc(out->data, nlen);
      if (!nd) { Value v; v.type=VAL_BYTES; v.as.by=out; value_free(&v); return -1; }
      memset(nd + out->len, 0, nlen - out->len);
      out->data = nd;
      out->cap = nlen;
      out->len = nlen;
    }
  }
  /* terminator */
  out->data[o++] = 0;
  out->data[o++] = 0;
  /* shrink to exact */
  out->len = o;
  Value v; v.type = VAL_BYTES; v.as.by = out;
  return push_val(vm, v);
}

static int host_bytes_utf16lez_to_str(struct VM* vm, int argc, struct Value* args) {
  if (argc != 3 || args[0].type != VAL_BYTES || args[1].type != VAL_INT || args[2].type != VAL_INT) return -1;
  BcBytes* b = args[0].as.by;
  int64_t off = args[1].as.i;
  int64_t max_u16 = args[2].as.i;
  if (off < 0 || (uint64_t)off > _bc_bytes_len(b)) return -1;
  if (max_u16 < 0) return -1;
  size_t nbytes = _bc_bytes_len(b);
  size_t i = (size_t)off;
  size_t outcap = (size_t)max_u16 * 4 + 1;
  char* out = (char*)malloc(outcap);
  if (!out) return -1;
  size_t o = 0;
  int64_t units = 0;
  while (i + 1 < nbytes && units < max_u16) {
    uint16_t w1 = (uint16_t)(b->data[i] | (b->data[i+1] << 8));
    i += 2;
    units++;
    if (w1 == 0) break;
    uint32_t cp = w1;
    if (w1 >= 0xD800 && w1 <= 0xDBFF) {
      if (i + 1 >= nbytes) { cp = 0xFFFD; }
      else {
        uint16_t w2 = (uint16_t)(b->data[i] | (b->data[i+1] << 8));
        if (w2 >= 0xDC00 && w2 <= 0xDFFF) {
          i += 2;
          units++;
          cp = 0x10000 + (((uint32_t)(w1 - 0xD800) << 10) | (uint32_t)(w2 - 0xDC00));
        } else {
          cp = 0xFFFD;
        }
      }
    }
    /* encode cp to utf8 */
    if (cp < 0x80) {
      out[o++] = (char)cp;
    } else if (cp < 0x800) {
      out[o++] = (char)(0xC0 | (cp >> 6));
      out[o++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out[o++] = (char)(0xE0 | (cp >> 12));
      out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
      out[o++] = (char)(0x80 | (cp & 0x3F));
    } else {
      out[o++] = (char)(0xF0 | (cp >> 18));
      out[o++] = (char)(0x80 | ((cp >> 12) & 0x3F));
      out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
      out[o++] = (char)(0x80 | (cp & 0x3F));
    }
    if (o + 5 >= outcap) {
      outcap *= 2;
      char* nd = (char*)realloc(out, outcap);
      if (!nd) { free(out); return -1; }
      out = nd;
    }
  }
  out[o] = '\0';
  Value v = _bc_make_string(out, o);
  free(out);
  return push_val(vm, v);
}

static int host_sys_ptr_size(struct VM* vm, int argc, struct Value* args) {
  (void)vm; (void)args;
  if (argc != 0) return -1;
  return push_val(vm, _bc_make_int((int64_t)sizeof(void*)));
}

static int host_sys_os_name(struct VM* vm, int argc, struct Value* args) {
  (void)args;
  if (argc != 0) return -1;
#ifdef _WIN32
  const char* s = "windows";
#else
  const char* s = "linux";
#endif
  return push_val(vm, _bc_make_string(s, strlen(s)));
}
