
#include "host.h"
#include "bytecode.h"
#include "platform.h"
#include "policy.h"
#include "vm_internal.h"
#include "debug.h"
#include "syslib.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef BCVM_HAVE_CURL
#include <curl/curl.h>
#endif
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
#include <direct.h>
#endif
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/statvfs.h>
#include <dirent.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#endif
#include <errno.h>
#include <fcntl.h>
#if defined(_WIN32)
/* MinGW: declaration lives in <stdlib.h>; avoid conflicting extern. */
#else
#include <unistd.h>
extern char **environ;
#endif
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

typedef struct MemBlock {
  unsigned char* data;
  size_t len;
  int refcount;
} MemBlock;

typedef struct MemHandleEnt {
  int in_use;
  MemBlock* blk;
  size_t off;
  size_t len;
  int persistent;
  int scope;
} MemHandleEnt;

#define BCVM_MAX_MEM_HANDLES 256

typedef struct {
  int in_use;
  char* name;
  void* h;
} FfiLibEnt;

typedef struct {
  int in_use;
  uint8_t lib_idx; /* index into ffi_libs */
  char* name;
  void* addr;
} FfiSymEnt;

/* FFI dispatch hooks: when a hooked symbol is called via ffi.call, the
   bytecode proc runs instead with the original arguments; the proc's return
   value (int) becomes the ffi.call result. The original native function stays
   reachable through a "<lib>!__orig.<sym>" symbol alias so the proc can chain
   to it (sleep-obfuscation, argument rewrite, deny-and-log...). */
#define BCVM_MAX_HOOKS 16
typedef struct {
  int in_use;
  int depth;         /* reentrancy guard: >0 = proc running, bypass native */
  int sidx;          /* hooked ffi symbol index */
  int proc_id;       /* bytecode proc redirected to */
  char* name;        /* display name of the hooked symbol */
} HookEnt;

struct Host {
  SocketEntry sockets[BCVM_MAX_SOCKETS];
  uint64_t rng_state;
  WsEntry ws[BCVM_MAX_WS];

  /* Managed memory layer */
  int mem_scope;
  MemHandleEnt mem[BCVM_MAX_MEM_HANDLES];

  /* Dynamic FFI caches */
  uint64_t ffi_last_err;
  FfiLibEnt ffi_libs[64];
  FfiSymEnt ffi_syms[256];

  /* FFI dispatch hooks */
  HookEnt hooks[BCVM_MAX_HOOKS];

  /* Runtime argv support (set by agent for runbc) */
  int rt_argc;
  char **rt_argv;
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


/* === Managed memory & bytes helpers === */

static inline int64_t v_as_i64(const Value* v, int* ok){
  if (!v) { if(ok) *ok=0; return 0; }
  if (v->type == VAL_INT) { if(ok) *ok=1; return v->as.i; }
  if (v->type == VAL_BOOL) { if(ok) *ok=1; return v->as.b ? 1 : 0; }
  if(ok) *ok=0;
  return 0;
}

static inline int expect_int(const Value* v, int64_t* out){
  int ok=0; int64_t x=v_as_i64(v,&ok);
  if(!ok) return -1;
  *out=x;
  return 0;
}

static inline int expect_bytes(const Value* v, const BcBytes** out){
  if(!v || v->type!=VAL_BYTES || !v->as.by) return -1;
  *out=v->as.by;
  return 0;
}

static inline int expect_string(const Value* v, const char** out, size_t* out_len){
  if(!v || v->type!=VAL_STRING || !v->as.s) return -1;
  *out=_bc_str_cstr(v->as.s);
  if(out_len) *out_len=_bc_str_len(v->as.s);
  return 0;
}

/* === Dynamic FFI (imports + calls) ===
 *
 * Minimal, dependency-free FFI layer intended for benign plugin/scripting use.
 *
 * Supported in this first iteration:
 *   - dynamic symbol resolution via syslib_open/syslib_sym
 *   - calling conventions handled by the C compiler (Win64 + SysV x86_64)
 *   - arguments: int/bool/nil -> u64, bytes -> pointer to bytes data
 *   - return: u64 (pushed as VAL_INT)
 *
 * Not supported (by design): floats, structs-by-value, varargs, callbacks.
 */

static inline void ffi_clear_os_err(Host* h){
  (void)h;
#ifdef _WIN32
  SetLastError(0);
#else
  errno = 0;
#endif
}

static inline void ffi_capture_os_err(Host* h){
#ifdef _WIN32
  h->ffi_last_err = (uint64_t)GetLastError();
#else
  h->ffi_last_err = (uint64_t)errno;
#endif
}

static inline void ffi_set_err_fallback(Host* h){
  ffi_capture_os_err(h);
  if (h->ffi_last_err == 0) h->ffi_last_err = 1;
}

static int ffi_find_lib(Host* h, const char* name){
  for(int i=0;i<64;i++){
    if(h->ffi_libs[i].in_use && h->ffi_libs[i].name && strcmp(h->ffi_libs[i].name, name)==0)
      return i;
  }
  return -1;
}

static int ffi_open_lib(Host* h, const char* name){
  int idx = ffi_find_lib(h, name);
  if(idx >= 0) return idx;
  for(int i=0;i<64;i++){
    if(!h->ffi_libs[i].in_use){
      void* lh = syslib_open(name);
      if(!lh){ ffi_set_err_fallback(h); return -1; }
      h->ffi_libs[i].in_use = 1;
      h->ffi_libs[i].name = strdup(name);
      h->ffi_libs[i].h = lh;
      h->ffi_last_err = 0;
      return i;
    }
  }
  h->ffi_last_err = 2; /* table full */
  return -1;
}

static int ffi_find_sym(Host* h, int lib_idx, const char* name){
  for(int i=0;i<256;i++){
    if(h->ffi_syms[i].in_use && h->ffi_syms[i].lib_idx == (uint8_t)lib_idx && h->ffi_syms[i].name && strcmp(h->ffi_syms[i].name,name)==0)
      return i;
  }
  return -1;
}

static int ffi_resolve_sym(Host* h, int lib_idx, const char* name){
  int sidx = ffi_find_sym(h, lib_idx, name);
  if(sidx >= 0) return sidx;
  if(lib_idx < 0 || lib_idx >= 64 || !h->ffi_libs[lib_idx].in_use) { h->ffi_last_err = 3; return -1; }
  void* addr = syslib_sym(h->ffi_libs[lib_idx].h, name);
  if(!addr){ ffi_set_err_fallback(h); return -1; }
  for(int i=0;i<256;i++){
    if(!h->ffi_syms[i].in_use){
      h->ffi_syms[i].in_use = 1;
      h->ffi_syms[i].lib_idx = (uint8_t)lib_idx;
      h->ffi_syms[i].name = strdup(name);
      h->ffi_syms[i].addr = addr;
      h->ffi_last_err = 0;
      return i;
    }
  }
  h->ffi_last_err = 4; /* table full */
  return -1;
}

static int host_ffi_import(struct VM* vm, int argc, Value* args){
  if (!vm->policy || !vm->policy->allow_ffi) return -1;
#if UINTPTR_MAX != 0xFFFFFFFFFFFFFFFFull
  /* This minimal FFI implementation is only supported on 64-bit builds.
     (32-bit calling conventions/widths are not handled here.) */
  if (vm->host) vm->host->ffi_last_err = 5;
  return -1;
#endif
  const char* lib=NULL; const char* sym=NULL;
  if(argc!=2 || expect_string(&args[0],&lib,NULL)!=0 || expect_string(&args[1],&sym,NULL)!=0) return -1;
  Host* h = vm->host;
  if(!h) return -1;
  h->ffi_last_err = 0;
  int lidx = ffi_open_lib(h, lib);
  if(lidx < 0) return -1;
  int sidx = ffi_resolve_sym(h, lidx, sym);
  if(sidx < 0) return -1;
  return push_val(vm, _bc_make_int((int64_t)(sidx+1)));
}

/* === FFI dispatch hooks === */

static struct ProcEnt* find_proc(struct VM* vm, uint16_t proc_id);

/* Called from vm_ret_frame when a hook frame returns. Deliberately tolerant:
   an ignored slot id (removed hook) must never break the frame return. */
void host_hook_depth_leave(Host* h, int slot){
  if (!h || slot < 0 || slot >= BCVM_MAX_HOOKS) return;
  if (h->hooks[slot].depth > 0) h->hooks[slot].depth--;
}

static HookEnt* hook_find_by_sidx(Host* h, int sidx){
  for (int i = 0; i < BCVM_MAX_HOOKS; i++){
    if (h->hooks[i].in_use && h->hooks[i].sidx == sidx) return &h->hooks[i];
  }
  return NULL;
}

static int host_hook_install(struct VM* vm, int argc, Value* args){
  if (!vm->policy || !vm->policy->allow_ffi) return -1;
  Host* h = vm->host;
  if (!h) return -1;
  int64_t sym_h = 0, proc_id = 0;
  if (argc != 2 || expect_int(&args[0], &sym_h) != 0 || expect_int(&args[1], &proc_id) != 0)
    return -1;
  if (proc_id < 0 || proc_id > 65535) return -1;
  int sidx = (int)sym_h - 1;
  if (sidx < 0 || sidx >= 256 || !h->ffi_syms[sidx].in_use || !h->ffi_syms[sidx].addr) return -1;
  if (!find_proc(vm, (uint16_t)proc_id)) return -1;
  if (hook_find_by_sidx(h, sidx)) return -1; /* already hooked */

  HookEnt* hk = NULL;
  for (int i = 0; i < BCVM_MAX_HOOKS; i++){
    if (!h->hooks[i].in_use){ hk = &h->hooks[i]; break; }
  }
  if (!hk) return -1; /* table full */

  /* Register a __orig.<name> alias so the hook proc can call the real
     function through plain ffi.call. ffi_resolve_sym finds table entries
     before dlsym, so the alias resolves to the ORIGINAL address even while
     the symbol is hooked. */
  char orig_name[256];
  int n = snprintf(orig_name, sizeof(orig_name), "__orig.%s", h->ffi_syms[sidx].name ? h->ffi_syms[sidx].name : "?");
  orig_name[sizeof(orig_name)-1] = '\0';
  (void)n;
  int osidx = ffi_find_sym(h, h->ffi_syms[sidx].lib_idx, orig_name);
  if (osidx < 0){
    /* not yet aliased: create the table entry now (before hooking) */
    FfiSymEnt* os = NULL;
    for (int i = 0; i < 256; i++){
      if (!h->ffi_syms[i].in_use){ os = &h->ffi_syms[i]; break; }
    }
    if (!os) return -1;
    os->in_use = 1;
    os->lib_idx = h->ffi_syms[sidx].lib_idx;
    os->name = strdup(orig_name);
    os->addr = h->ffi_syms[sidx].addr;
    if (!os->name){ os->in_use = 0; return -1; }
  }

  hk->in_use = 1;
  hk->depth = 0;
  hk->sidx = sidx;
  hk->proc_id = (int)proc_id;
  hk->name = h->ffi_syms[sidx].name; /* borrowed display name (ffi table owns it) */
  return push_val(vm, _bc_make_int((int64_t)((int)(hk - h->hooks) + 1)));
}

static int host_hook_remove(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  if (!h) return -1;
  if (argc != 1 || args[0].type != VAL_INT) return -1;
  int64_t hid = 0;
  if (expect_int(&args[0], &hid) != 0) return -1;
  int slot = (int)hid - 1;
  if (slot < 0 || slot >= BCVM_MAX_HOOKS) return push_val(vm, _bc_make_int(0));
  HookEnt* hk = &h->hooks[slot];
  if (!hk->in_use) return push_val(vm, _bc_make_int(0));
  hk->in_use = 0;
  hk->depth = 0;
  hk->sidx = -1;
  hk->proc_id = -1;
  hk->name = NULL; /* borrowed, ffi table owns it */
  return push_val(vm, _bc_make_int(1));
}

/* If this ffi.call target is hooked, redirect the call to the hook proc:
   push copies of the call args, open a hook frame and jump to the proc.
   The proc's return value is delivered by the frame-return path (one value,
   hostcall convention). Fails soft: any precondition miss falls through to
   the native call (depth guard, missing proc, arity mismatch, no frame). */
static int hook_try_dispatch(struct VM* vm, Host* h, int sidx, int n, Value* ffi_args){
  HookEnt* hk = hook_find_by_sidx(h, sidx);
  if (!hk || hk->depth > 0) return 0;
  struct ProcEnt* pe = find_proc(vm, (uint16_t)hk->proc_id);
  if (!pe || pe->argc != n) return 0;
  if (vm->fp >= BCVM_MAX_FRAMES) return 0;

  /* need n stack slots below the cap */
  if (n > 0 && vm->sp + n > BCVM_MAX_STACK) return 0;

  int pushed = 0;
  for (int i = 0; i < n; i++){
    Value c;
    if (!value_copy(&c, &ffi_args[i + 1])){
      for (int j = 0; j < pushed; j++) value_free(&vm->stack[--vm->sp]);
      return 0;
    }
    if (!vm_push(vm, c)){
      value_free(&c);
      for (int j = 0; j < pushed; j++) value_free(&vm->stack[--vm->sp]);
      return 0;
    }
    pushed++;
  }

  struct CallFrame* fr = &vm->frames[vm->fp++];
  fr->proc_id = (uint16_t)hk->proc_id;
  fr->argc = (uint8_t)n;
  fr->ret_off = (uint32_t)(vm->ip - vm->bc->code);
  fr->base_sp = vm->sp - n;
  fr->caller_bc = vm->bc;
  fr->discard_ret = 0;
  fr->hook_ret = 1;
  fr->hook_slot = (uint8_t)(hk - h->hooks) + 1;

  hk->depth++;
  if (pe->bc) { vm->bc = pe->bc; vm->code_end = vm->bc->code + vm->bc->code_size; }
  vm->ip = vm->bc->code + pe->addr;
  return 1;
}

static int host_ffi_call(struct VM* vm, int argc, Value* args){
  if (!vm->policy || !vm->policy->allow_ffi) return -1;
#if UINTPTR_MAX != 0xFFFFFFFFFFFFFFFFull
  if (vm->host) vm->host->ffi_last_err = 5;
  return -1;
#endif
  if(argc < 1) return -1;
  int64_t hnd=0; if(expect_int(&args[0],&hnd)!=0) return -1;
  int sidx = (int)hnd - 1;
  Host* h = vm->host;
  if(!h || sidx < 0 || sidx >= 256 || !h->ffi_syms[sidx].in_use || !h->ffi_syms[sidx].addr) return -1;
  int n = argc - 1;
  if(n > 10) return -1;
  /* Dispatch hook: if this symbol is hooked, jump to the bytecode proc and
     let its return value become the ffi.call result (1 value, hostcall
     convention). Falls through to the native call on any precondition. */
  if (hook_try_dispatch(vm, h, sidx, n, args) != 0) return 0;
  uint64_t argv[10] = {0};
  for(int i=0;i<n;i++){
    Value* v = &args[i+1];
    if(v->type == VAL_INT) argv[i] = (uint64_t)(uint64_t)v->as.i;
    else if(v->type == VAL_BOOL) argv[i] = v->as.b ? 1u : 0u;
    else if(v->type == VAL_NIL) argv[i] = 0;
    else if(v->type == VAL_BYTES && v->as.by) argv[i] = (uint64_t)(uintptr_t)_bc_bytes_data(v->as.by);
    else return -1;
  }
  h->ffi_last_err = 0;
  ffi_clear_os_err(h);
  uint64_t r = 0;
  if (sys_ffi_call_guarded(h->ffi_syms[sidx].addr, argv, n, &r) != 0){
    /* The native call faulted (e.g. wrong signature or bad pointer) but the
       VM survived. Report it as ffi error 6 and return nil to the caller. */
    h->ffi_last_err = 6;
    return push_val(vm, _bc_make_nil());
  }
  ffi_capture_os_err(h);
  return push_val(vm, _bc_make_int((int64_t)r));
}

static int host_ffi_last_err(struct VM* vm, int argc, Value* args){
  (void)args;
  if(argc!=0) return -1;
  Host* h = vm->host;
  if(!h) return -1;
  return push_val(vm, _bc_make_int((int64_t)h->ffi_last_err));
}

static int host_ffi_clear_err(struct VM* vm, int argc, Value* args){
  (void)args;
  if(argc!=0) return -1;
  Host* h = vm->host;
  if(!h) return -1;
  h->ffi_last_err = 0;
  ffi_clear_os_err(h);
  return push_val(vm, _bc_make_int(0));
}

static int host_ffi_close_lib(struct VM* vm, int argc, Value* args){
  if (!vm->policy || !vm->policy->allow_ffi) return -1;
  const char* lib=NULL; if(argc!=1 || expect_string(&args[0],&lib,NULL)!=0) return -1;
  Host* h = vm->host;
  if(!h) return -1;
  int idx = ffi_find_lib(h, lib);
  if(idx < 0) return push_val(vm, _bc_make_int(0));
  /* drop dispatch hooks that target symbols of this library first: their
     display names are borrowed from the ffi symbol table */
  for (int i = 0; i < BCVM_MAX_HOOKS; i++){
    if (h->hooks[i].in_use &&
        h->ffi_syms[h->hooks[i].sidx].lib_idx == (uint8_t)idx){
      h->hooks[i].in_use = 0; h->hooks[i].depth = 0; h->hooks[i].sidx = -1;
      h->hooks[i].proc_id = -1; h->hooks[i].name = NULL;
    }
  }
  /* invalidate symbols */
  for(int i=0;i<256;i++){
    if(h->ffi_syms[i].in_use && h->ffi_syms[i].lib_idx == (uint8_t)idx){
      h->ffi_syms[i].in_use = 0;
      if(h->ffi_syms[i].name) free(h->ffi_syms[i].name);
      memset(&h->ffi_syms[i],0,sizeof(h->ffi_syms[i]));
    }
  }
  syslib_close(h->ffi_libs[idx].h);
  if(h->ffi_libs[idx].name) free(h->ffi_libs[idx].name);
  memset(&h->ffi_libs[idx],0,sizeof(h->ffi_libs[idx]));
  h->ffi_last_err = 0;
  return push_val(vm, _bc_make_int(1));
}

static uint64_t load_le(const unsigned char* p, int width){
  uint64_t r=0;
  for(int i=0;i<width;i++) r |= ((uint64_t)p[i]) << (8*i);
  return r;
}
static void store_le(unsigned char* p, int width, uint64_t v){
  for(int i=0;i<width;i++) p[i] = (unsigned char)((v >> (8*i)) & 0xFF);
}
static int valid_width(int64_t w){
  return (w==1||w==2||w==4||w==8);
}

static int mem_alloc_slot(Host* h){
  for(int i=0;i<BCVM_MAX_MEM_HANDLES;i++){
    if(!h->mem[i].in_use){
      memset(&h->mem[i],0,sizeof(h->mem[i]));
      h->mem[i].in_use=1;
      return i+1; /* handle */
    }
  }
  return 0;
}

static MemHandleEnt* mem_get_ent(Host* h, int handle){
  if(handle<=0||handle>BCVM_MAX_MEM_HANDLES) return NULL;
  MemHandleEnt* e=&h->mem[handle-1];
  if(!e->in_use) return NULL;
  return e;
}

static void memblock_incref(MemBlock* b){ if(b) b->refcount++; }
static void memblock_decref(MemBlock* b){
  if(!b) return;
  if(--b->refcount<=0){
    free(b->data);
    free(b);
  }
}

static int mem_free_handle(Host* h, int handle){
  MemHandleEnt* e=mem_get_ent(h,handle);
  if(!e) return 0;
  memblock_decref(e->blk);
  memset(e,0,sizeof(*e));
  return 1;
}

static MemBlock* memblock_new(size_t len){
  MemBlock* b=(MemBlock*)calloc(1,sizeof(MemBlock));
  if(!b) return NULL;
  b->len=len;
  b->refcount=1;
  b->data=(unsigned char*)calloc(len?len:1,1);
  if(!b->data){ free(b); return NULL; }
  return b;
}

/* ---- Hex helpers ---- */
static int hex_val(int c){
  if(c>='0'&&c<='9') return c-'0';
  if(c>='a'&&c<='f') return 10+(c-'a');
  if(c>='A'&&c<='F') return 10+(c-'A');
  return -1;
}

static Value bytes_clone_and_mutate(const BcBytes* b, size_t new_len){
  size_t old = b ? _bc_bytes_len(b) : 0;
  size_t n = new_len;
  unsigned char* tmp = (unsigned char*)calloc(n?n:1,1);
  if(tmp && b && old){
    size_t c = old < n ? old : n;
    memcpy(tmp, _bc_bytes_data(b), c);
  }
  Value v = _bc_make_bytes(tmp, n);
  free(tmp);
  return v;
}

/* ---- UTF conversions (UTF-8 <-> UTF-16LE) ---- */
static int utf8_decode_one(const unsigned char* s, size_t n, size_t* adv, uint32_t* cp){
  if(!n) return -1;
  unsigned char c=s[0];
  if(c<0x80){ *cp=c; *adv=1; return 0; }
  if((c&0xE0)==0xC0){
    if(n<2) return -1;
    unsigned char c1=s[1];
    if((c1&0xC0)!=0x80) return -1;
    uint32_t v=((c&0x1F)<<6)|(c1&0x3F);
    if(v<0x80) return -1; /* overlong */
    *cp=v; *adv=2; return 0;
  }
  if((c&0xF0)==0xE0){
    if(n<3) return -1;
    unsigned char c1=s[1], c2=s[2];
    if((c1&0xC0)!=0x80||(c2&0xC0)!=0x80) return -1;
    uint32_t v=((c&0x0F)<<12)|((c1&0x3F)<<6)|(c2&0x3F);
    if(v<0x800) return -1;
    if(v>=0xD800 && v<=0xDFFF) return -1;
    *cp=v; *adv=3; return 0;
  }
  if((c&0xF8)==0xF0){
    if(n<4) return -1;
    unsigned char c1=s[1], c2=s[2], c3=s[3];
    if((c1&0xC0)!=0x80||(c2&0xC0)!=0x80||(c3&0xC0)!=0x80) return -1;
    uint32_t v=((c&0x07)<<18)|((c1&0x3F)<<12)|((c2&0x3F)<<6)|(c3&0x3F);
    if(v<0x10000 || v>0x10FFFF) return -1;
    *cp=v; *adv=4; return 0;
  }
  return -1;
}

static void utf8_append(char** buf, size_t* len, size_t* cap, uint32_t cp){
  unsigned char out[4];
  size_t n=0;
  if(cp<=0x7F){ out[0]=cp; n=1; }
  else if(cp<=0x7FF){ out[0]=0xC0|((cp>>6)&0x1F); out[1]=0x80|(cp&0x3F); n=2; }
  else if(cp<=0xFFFF){ out[0]=0xE0|((cp>>12)&0x0F); out[1]=0x80|((cp>>6)&0x3F); out[2]=0x80|(cp&0x3F); n=3; }
  else { out[0]=0xF0|((cp>>18)&0x07); out[1]=0x80|((cp>>12)&0x3F); out[2]=0x80|((cp>>6)&0x3F); out[3]=0x80|(cp&0x3F); n=4; }
  if(*len + n + 1 > *cap){
    size_t ncap = (*cap?*cap:64);
    while(*len + n + 1 > ncap) ncap*=2;
    *buf = (char*)realloc(*buf, ncap);
    *cap = ncap;
  }
  memcpy(*buf + *len, out, n);
  *len += n;
  (*buf)[*len] = '\0';
}

static Value utf8_to_utf16lez(const char* in, size_t in_len){
  const unsigned char* s=(const unsigned char*)in;
  size_t i=0;
  /* worst case: 2 u16 per codepoint + null */
  size_t cap_u16 = in_len + 2;
  unsigned char* out=(unsigned char*)calloc(cap_u16*2,1);
  size_t out_u16=0;
  while(i<in_len){
    size_t adv=0; uint32_t cp=0;
    if(utf8_decode_one(s+i, in_len-i, &adv, &cp)!=0){
      cp=0xFFFD; adv=1;
    }
    i += adv;
    if(cp<=0xFFFF){
      uint16_t w=(uint16_t)cp;
      out[out_u16*2+0]=(unsigned char)(w & 0xFF);
      out[out_u16*2+1]=(unsigned char)((w>>8)&0xFF);
      out_u16++;
    } else {
      cp -= 0x10000;
      uint16_t hi = 0xD800 | ((cp>>10)&0x3FF);
      uint16_t lo = 0xDC00 | (cp & 0x3FF);
      out[out_u16*2+0]=(unsigned char)(hi & 0xFF);
      out[out_u16*2+1]=(unsigned char)((hi>>8)&0xFF);
      out_u16++;
      out[out_u16*2+0]=(unsigned char)(lo & 0xFF);
      out[out_u16*2+1]=(unsigned char)((lo>>8)&0xFF);
      out_u16++;
    }
    if((out_u16+2)*2 > cap_u16*2){
      cap_u16 *= 2;
      out = (unsigned char*)realloc(out, cap_u16*2);
    }
  }
  /* null-terminate */
  out[out_u16*2+0]=0; out[out_u16*2+1]=0;
  Value v = _bc_make_bytes(out, (out_u16+1)*2);
  free(out);
  return v;
}

static Value utf16lez_to_utf8(const unsigned char* in, size_t in_len, size_t max_u16){
  size_t n_u16 = in_len/2;
  if(max_u16 && max_u16 < n_u16) n_u16 = max_u16;
  char* buf=NULL; size_t len=0, cap=0;
  size_t i=0;
  while(i<n_u16){
    uint16_t w = (uint16_t)(in[i*2] | (in[i*2+1]<<8));
    if(w==0) break;
    uint32_t cp=w;
    if(w>=0xD800 && w<=0xDBFF){
      if(i+1<n_u16){
        uint16_t w2=(uint16_t)(in[(i+1)*2] | (in[(i+1)*2+1]<<8));
        if(w2>=0xDC00 && w2<=0xDFFF){
          cp = 0x10000 + (((w-0xD800)<<10) | (w2-0xDC00));
          i += 2;
          utf8_append(&buf,&len,&cap,cp);
          continue;
        }
      }
      cp = 0xFFFD;
    } else if(w>=0xDC00 && w<=0xDFFF){
      cp = 0xFFFD;
    }
    i += 1;
    utf8_append(&buf,&len,&cap,cp);
  }
  if(!buf){
    return _bc_make_string("",0);
  }
  Value v=_bc_make_string(buf,len);
  free(buf);
  return v;
}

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

#endif /* BCVM_HAVE_CURL */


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



/* === Hostcalls: BYTES / MEM / UTF / SYS === */

static int host_bytes_new(struct VM* vm, int argc, Value* args){
  int64_t sz=0; if(argc!=1||expect_int(&args[0],&sz)!=0||sz<0) return -1;
  Value v = _bc_make_bytes(NULL,(size_t)sz);
  return push_val(vm,v);
}

static int host_bytes_len(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; if(argc!=1||expect_bytes(&args[0],&b)!=0) return -1;
  return push_val(vm,_bc_make_int((int64_t)_bc_bytes_len(b)));
}

static int host_bytes_slice(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0,len=0;
  if(argc!=3||expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&off)!=0||expect_int(&args[2],&len)!=0) return -1;
  if(off<0||len<0) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off>bl) return -1;
  if((size_t)off+(size_t)len>bl) return -1;
  Value v=_bc_make_bytes(_bc_bytes_data(b)+off,(size_t)len);
  return push_val(vm,v);
}

static int host_bytes_resize(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t newlen=0;
  if(argc!=2||expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&newlen)!=0||newlen<0) return -1;
  Value v = bytes_clone_and_mutate(b,(size_t)newlen);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  return push_val(vm,v);
}

static int host_bytes_fill(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0,len=0,bytev=0;
  if(argc!=4||expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&off)!=0||expect_int(&args[2],&len)!=0||expect_int(&args[3],&bytev)!=0) return -1;
  if(off<0||len<0) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off+(size_t)len>bl) return -1;
  Value v=bytes_clone_and_mutate(b,bl);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  memset(v.as.by->data+off,(unsigned char)(bytev&0xFF),(size_t)len);
  return push_val(vm,v);
}

static int host_bytes_copy(struct VM* vm, int argc, Value* args){
  const BcBytes* dst=NULL; const BcBytes* src=NULL; int64_t dst_off=0,src_off=0,len=0;
  if(argc!=5||expect_bytes(&args[0],&dst)!=0||expect_int(&args[1],&dst_off)!=0||expect_bytes(&args[2],&src)!=0||expect_int(&args[3],&src_off)!=0||expect_int(&args[4],&len)!=0) return -1;
  if(dst_off<0||src_off<0||len<0) return -1;
  size_t dl=_bc_bytes_len(dst), sl=_bc_bytes_len(src);
  if((size_t)dst_off+(size_t)len>dl) return -1;
  if((size_t)src_off+(size_t)len>sl) return -1;
  Value v=bytes_clone_and_mutate(dst,dl);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  memcpy(v.as.by->data+dst_off,_bc_bytes_data(src)+src_off,(size_t)len);
  return push_val(vm,v);
}

static int host_bytes_concat(struct VM* vm, int argc, Value* args){
  const BcBytes* a=NULL; const BcBytes* b=NULL;
  if(argc!=2||expect_bytes(&args[0],&a)!=0||expect_bytes(&args[1],&b)!=0) return -1;
  BcBytes* r=_bc_bytes_concat(a,b);
  if(!r) return -1;
  Value v; v.type=VAL_BYTES; v.as.by=r;
  return push_val(vm,v);
}

static int host_bytes_to_hex(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; if(argc!=1||expect_bytes(&args[0],&b)!=0) return -1;
  size_t n=_bc_bytes_len(b);
  const unsigned char* p=_bc_bytes_data(b);
  static const char* H="0123456789abcdef";
  char* out=(char*)malloc(n*2+1);
  if(!out) return -1;
  for(size_t i=0;i<n;i++){
    out[i*2]=H[(p[i]>>4)&0xF];
    out[i*2+1]=H[p[i]&0xF];
  }
  out[n*2]='\0';
  Value v=_bc_make_string(out,n*2);
  free(out);
  return push_val(vm,v);
}

static int host_bytes_from_hex(struct VM* vm, int argc, Value* args){
  const char* s=NULL; size_t sl=0;
  if(argc!=1||expect_string(&args[0],&s,&sl)!=0) return -1;
  unsigned char* out=(unsigned char*)malloc(sl/2+1);
  if(!out) return -1;
  size_t oi=0; int hi=-1;
  for(size_t i=0;i<sl;i++){
    int c=(unsigned char)s[i];
    if(c==' '||c=='\n'||c=='\r'||c=='\t'||c==':'||c=='_'||c=='-') continue;
    if(c=='0' && i+1<sl && (s[i+1]=='x'||s[i+1]=='X')){ i++; continue; }
    int v=hex_val(c);
    if(v<0){ free(out); return -1; }
    if(hi<0) hi=v;
    else { out[oi++]=(unsigned char)((hi<<4)|v); hi=-1; }
  }
  if(hi>=0){ free(out); return -1; }
  Value v=_bc_make_bytes(out,oi);
  free(out);
  return push_val(vm,v);
}

static int host_bytes_get_le(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0,w=0;
  if(argc!=3||expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&off)!=0||expect_int(&args[2],&w)!=0) return -1;
  if(off<0||!valid_width(w)) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off+(size_t)w>bl) return -1;
  uint64_t r=load_le(_bc_bytes_data(b)+off,(int)w);
  return push_val(vm,_bc_make_int((int64_t)r));
}

static int host_bytes_set_le(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0,w=0,val=0;
  if(argc!=4||expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&off)!=0||expect_int(&args[2],&w)!=0||expect_int(&args[3],&val)!=0) return -1;
  if(off<0||!valid_width(w)) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off+(size_t)w>bl) return -1;
  Value v=bytes_clone_and_mutate(b,bl);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  store_le(v.as.by->data+off,(int)w,(uint64_t)val);
  return push_val(vm,v);
}

/* ---- BYTES helpers (comparison/search/bitwise/packing) ---- */

static int host_bytes_eq(struct VM* vm, int argc, Value* args){
  const BcBytes* a=NULL; const BcBytes* b=NULL;
  if(argc!=2||expect_bytes(&args[0],&a)!=0||expect_bytes(&args[1],&b)!=0) return -1;
  size_t al=_bc_bytes_len(a), bl=_bc_bytes_len(b);
  if(al!=bl) return push_val(vm,_bc_make_bool_false());
  if(al==0) return push_val(vm,_bc_make_bool_true());
  int eq = memcmp(_bc_bytes_data(a), _bc_bytes_data(b), al)==0;
  return push_val(vm, eq ? _bc_make_bool_true() : _bc_make_bool_false());
}

static int host_bytes_cmp(struct VM* vm, int argc, Value* args){
  const BcBytes* a=NULL; const BcBytes* b=NULL;
  if(argc!=2||expect_bytes(&args[0],&a)!=0||expect_bytes(&args[1],&b)!=0) return -1;
  size_t al=_bc_bytes_len(a), bl=_bc_bytes_len(b);
  size_t n = al<bl?al:bl;
  int c = (n==0)?0:memcmp(_bc_bytes_data(a), _bc_bytes_data(b), n);
  int64_t out = 0;
  if(c<0) out=-1;
  else if(c>0) out=1;
  else if(al<bl) out=-1;
  else if(al>bl) out=1;
  return push_val(vm,_bc_make_int(out));
}

static int host_bytes_find(struct VM* vm, int argc, Value* args){
  const BcBytes* hay=NULL; const BcBytes* ndl=NULL; int64_t start=0;
  if(argc!=2 && argc!=3) return -1;
  if(expect_bytes(&args[0],&hay)!=0||expect_bytes(&args[1],&ndl)!=0) return -1;
  if(argc==3 && expect_int(&args[2],&start)!=0) return -1;
  if(start<0) return -1;
  size_t hl=_bc_bytes_len(hay), nl=_bc_bytes_len(ndl);
  if((size_t)start>hl) return push_val(vm,_bc_make_int(-1));
  if(nl==0) return push_val(vm,_bc_make_int(start));
  if(nl>hl-(size_t)start) return push_val(vm,_bc_make_int(-1));
  const unsigned char* hp=_bc_bytes_data(hay);
  const unsigned char* np=_bc_bytes_data(ndl);
  for(size_t i=(size_t)start; i+nl<=hl; i++){
    if(hp[i]==np[0] && memcmp(hp+i,np,nl)==0) return push_val(vm,_bc_make_int((int64_t)i));
  }
  return push_val(vm,_bc_make_int(-1));
}

static int host_bytes_find_byte(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t bytev=0, start=0;
  if(argc!=2 && argc!=3) return -1;
  if(expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&bytev)!=0) return -1;
  if(argc==3 && expect_int(&args[2],&start)!=0) return -1;
  if(start<0) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)start>bl) return push_val(vm,_bc_make_int(-1));
  unsigned char needle=(unsigned char)(bytev&0xFF);
  const unsigned char* p=_bc_bytes_data(b);
  for(size_t i=(size_t)start;i<bl;i++){
    if(p[i]==needle) return push_val(vm,_bc_make_int((int64_t)i));
  }
  return push_val(vm,_bc_make_int(-1));
}

static int bytes_bitwise_binop(struct VM* vm, int argc, Value* args, int op){
  const BcBytes* a=NULL; const BcBytes* b=NULL;
  if(argc!=2||expect_bytes(&args[0],&a)!=0||expect_bytes(&args[1],&b)!=0) return -1;
  size_t al=_bc_bytes_len(a), bl=_bc_bytes_len(b);
  if(al!=bl) return -1;
  Value v=_bc_make_bytes(NULL,al);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  const unsigned char* ap=_bc_bytes_data(a);
  const unsigned char* bp=_bc_bytes_data(b);
  unsigned char* rp=v.as.by->data;
  for(size_t i=0;i<al;i++){
    unsigned char x=ap[i], y=bp[i];
    switch(op){
      case 0: rp[i]=(unsigned char)(x^y); break;
      case 1: rp[i]=(unsigned char)(x&y); break;
      case 2: rp[i]=(unsigned char)(x|y); break;
      default: return -1;
    }
  }
  return push_val(vm,v);
}

static int host_bytes_xor(struct VM* vm, int argc, Value* args){ return bytes_bitwise_binop(vm,argc,args,0); }
static int host_bytes_and(struct VM* vm, int argc, Value* args){ return bytes_bitwise_binop(vm,argc,args,1); }
static int host_bytes_or (struct VM* vm, int argc, Value* args){ return bytes_bitwise_binop(vm,argc,args,2); }

static int host_bytes_pack_le(struct VM* vm, int argc, Value* args){
  int64_t w=0,val=0;
  if(argc!=2||expect_int(&args[0],&w)!=0||expect_int(&args[1],&val)!=0) return -1;
  if(!valid_width(w)) return -1;
  Value v=_bc_make_bytes(NULL,(size_t)w);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  store_le(v.as.by->data,(int)w,(uint64_t)val);
  return push_val(vm,v);
}

static int host_bytes_append_le(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t w=0,val=0;
  if(argc!=3||expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&w)!=0||expect_int(&args[2],&val)!=0) return -1;
  if(!valid_width(w)) return -1;
  size_t bl=_bc_bytes_len(b);
  Value v=bytes_clone_and_mutate(b, bl + (size_t)w);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  store_le(v.as.by->data + bl, (int)w, (uint64_t)val);
  return push_val(vm,v);
}

/* ---- MEM (handles) ---- */

/* ---- shared mem/arg helpers (dedupe the MEM hostcall family) ---- */

/* noinline variants: under LTO, inlining these back into every call site
   re-duplicates the body and GROWS the binary (verified with the
   Release+SIZEOPT build). */
#if defined(__GNUC__) || defined(__clang__)
#define H_NOINLINE __attribute__((noinline))
#else
#define H_NOINLINE
#endif

/* Parse n leading INTEGER arguments into out[] (0 = ok, -1 = type error). */
static int H_NOINLINE ints_from(Value* a, int n, int64_t* out){
  while (n--){ if (expect_int(a, out) != 0) return -1; a++; out++; }
  return 0;
}

/* Resolve a MEM handle to its entry (NULL when the handle is free/invalid). */
static MemHandleEnt* H_NOINLINE mem_ent(Host* h, int64_t handle){
  MemHandleEnt* e = mem_get_ent(h, (int)handle);
  return (e && e->blk) ? e : NULL;
}

/* Resolve a MEM handle and validate the [off, off+len) window inside it.
   Returns the window's base address (blk->data + blk->off), NULL on error. */
static const unsigned char* H_NOINLINE mem_window(Host* h, int64_t handle,
                                        int64_t off, int64_t len){
  MemHandleEnt* e = mem_ent(h, handle);
  if (!e) return NULL;
  if (off < 0 || len < 0 || (size_t)off + (size_t)len > e->len) return NULL;
  return e->blk->data + e->off;
}

static int host_mem_scope_push(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  (void)vm; (void)args; if(argc!=0) return -1;
  h->mem_scope++;
  return push_val(vm,_bc_make_int(h->mem_scope));
}

static int host_mem_scope_pop(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  (void)args; if(argc!=0) return -1;
  int freed=0;
  for(int i=0;i<BCVM_MAX_MEM_HANDLES;i++){
    MemHandleEnt* e=&h->mem[i];
    if(e->in_use && !e->persistent && e->scope==h->mem_scope){
      freed += mem_free_handle(h,i+1);
    }
  }
  if(h->mem_scope>0) h->mem_scope--;
  return push_val(vm,_bc_make_int(freed));
}

static int host_mem_new(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t sz=0; if(argc!=1||expect_int(&args[0],&sz)!=0||sz<0) return -1;
  MemBlock* b=memblock_new((size_t)sz);
  if(!b) return -1;
  int handle=mem_alloc_slot(h);
  if(!handle){ memblock_decref(b); return -1; }
  MemHandleEnt* e=mem_get_ent(h,handle);
  e->blk=b; e->off=0; e->len=b->len; e->persistent=0; e->scope=h->mem_scope;
  return push_val(vm,_bc_make_int(handle));
}

static int host_mem_pin_common(struct VM* vm, Host* h, int argc, Value* args, int persistent){
  const BcBytes* by=NULL; if(argc!=1||expect_bytes(&args[0],&by)!=0) return -1;
  size_t n=_bc_bytes_len(by);
  MemBlock* b=memblock_new(n);
  if(!b) return -1;
  if(n) memcpy(b->data,_bc_bytes_data(by),n);
  int handle=mem_alloc_slot(h);
  if(!handle){ memblock_decref(b); return -1; }
  MemHandleEnt* e=mem_get_ent(h,handle);
  e->blk=b; e->off=0; e->len=n; e->persistent=persistent; e->scope=h->mem_scope;
  return push_val(vm,_bc_make_int(handle));
}

static int host_mem_pin(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  return host_mem_pin_common(vm,h,argc,args,0);
}
static int host_mem_pin_persist(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  return host_mem_pin_common(vm,h,argc,args,1);
}

static int host_mem_unpin(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0; if(argc!=1||expect_int(&args[0],&handle)!=0) return -1;
  int freed=mem_free_handle(h,(int)handle);
  return push_val(vm,_bc_make_int(freed));
}

static int host_mem_ptr(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0; if(argc!=1||expect_int(&args[0],&handle)!=0) return -1;
  MemHandleEnt* e=mem_get_ent(h,(int)handle);
  if(!e||!e->blk) return -1;
  uintptr_t p=(uintptr_t)(e->blk->data + e->off);
  return push_val(vm,_bc_make_int((int64_t)p));
}

static int host_mem_size(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0; if(argc!=1||expect_int(&args[0],&handle)!=0) return -1;
  MemHandleEnt* e=mem_get_ent(h,(int)handle);
  if(!e) return -1;
  return push_val(vm,_bc_make_int((int64_t)e->len));
}

static int host_mem_slice(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0, off=0, len=0;
  if(argc!=3||expect_int(&args[0],&handle)!=0||expect_int(&args[1],&off)!=0||expect_int(&args[2],&len)!=0) return -1;
  if(off<0||len<0) return -1;
  MemHandleEnt* e=mem_get_ent(h,(int)handle);
  if(!e||!e->blk) return -1;
  if((size_t)off+(size_t)len>e->len) return -1;
  int nh=mem_alloc_slot(h);
  if(!nh) return -1;
  MemHandleEnt* ne=mem_get_ent(h,nh);
  ne->blk=e->blk; memblock_incref(ne->blk);
  ne->off=e->off+(size_t)off; ne->len=(size_t)len;
  ne->persistent=e->persistent; ne->scope=e->scope;
  return push_val(vm,_bc_make_int(nh));
}

static int host_mem_to_bytes(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0; if(argc!=1||expect_int(&args[0],&handle)!=0) return -1;
  MemHandleEnt* e=mem_get_ent(h,(int)handle);
  if(!e||!e->blk) return -1;
  Value v=_bc_make_bytes(e->blk->data+e->off,e->len);
  return push_val(vm,v);
}

static int host_mem_read(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[3];
  if(argc!=3||ints_from(args,3,v)!=0) return -1;
  const unsigned char* base=mem_window(h,v[0],v[1],v[2]);
  if(!base) return -1;
  return push_val(vm,_bc_make_bytes(base+(size_t)v[1],(size_t)v[2]));
}

static int host_mem_write(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[2]; const BcBytes* by=NULL;
  if(argc!=3||ints_from(args,2,v)!=0||expect_bytes(&args[2],&by)!=0) return -1;
  size_t n=_bc_bytes_len(by);
  const unsigned char* base=mem_window(h,v[0],v[1],(int64_t)n);
  if(!base) return -1;
  if(n) memcpy(base+(size_t)v[1],_bc_bytes_data(by),n);
  return push_val(vm,_bc_make_int((int64_t)n));
}

static int host_mem_get_le(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[3];
  if(argc!=3||ints_from(args,3,v)!=0||!valid_width(v[2])) return -1;
  const unsigned char* base=mem_window(h,v[0],v[1],v[2]);
  if(!base) return -1;
  uint64_t r=load_le(base+(size_t)v[1],(int)v[2]);
  return push_val(vm,_bc_make_int((int64_t)r));
}

static int host_mem_set_le(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[4];
  if(argc!=4||ints_from(args,4,v)!=0||!valid_width(v[2])) return -1;
  const unsigned char* base=mem_window(h,v[0],v[1],v[2]);
  if(!base) return -1;
  store_le(base+(size_t)v[1],(int)v[2],(uint64_t)v[3]);
  return push_val(vm,_bc_make_int(1));
}

static int host_mem_promote(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0; if(argc!=1||expect_int(&args[0],&handle)!=0) return -1;
  MemHandleEnt* e=mem_get_ent(h,(int)handle);
  if(!e) return -1;
  if(e->scope>0) e->scope--;
  return push_val(vm,_bc_make_int((int64_t)handle));
}

/* ---- MEM helpers (bulk ops) ---- */

static int host_mem_fill(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[4];
  if(argc!=4||ints_from(args,4,v)!=0) return -1;
  const unsigned char* base=mem_window(h,v[0],v[1],v[2]);
  if(!base) return -1;
  memset(base+(size_t)v[1],(unsigned char)(v[3]&0xFF),(size_t)v[2]);
  return push_val(vm,_bc_make_int(v[2]));
}

static int host_mem_copy(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[5];
  if(argc!=5||ints_from(args,5,v)!=0) return -1;
  const unsigned char* dp=mem_window(h,v[0],v[1],v[4]);
  if(!dp) return -1;
  const unsigned char* sp=mem_window(h,v[2],v[3],v[4]);
  if(!sp) return -1;
  memmove(dp+(size_t)v[1], sp+(size_t)v[3], (size_t)v[4]);
  return push_val(vm,_bc_make_int(v[4]));
}

static int host_mem_compare(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[5];
  if(argc!=5||ints_from(args,5,v)!=0) return -1;
  const unsigned char* ap=mem_window(h,v[0],v[1],v[4]);
  if(!ap) return -1;
  const unsigned char* bp=mem_window(h,v[2],v[3],v[4]);
  if(!bp) return -1;
  int c = (v[4]==0)?0:memcmp(ap+(size_t)v[1],bp+(size_t)v[3],(size_t)v[4]);
  int64_t out = (c<0)?-1:(c>0)?1:0;
  return push_val(vm,_bc_make_int(out));
}

static int host_mem_find_byte(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0, bytev=0, start=0;
  if(argc!=2 && argc!=3) return -1;
  if(expect_int(&args[0],&handle)!=0||expect_int(&args[1],&bytev)!=0) return -1;
  if(argc==3 && expect_int(&args[2],&start)!=0) return -1;
  if(start<0) return -1;
  MemHandleEnt* e=mem_ent(h,handle);
  if(!e) return -1;
  if((size_t)start>e->len) return push_val(vm,_bc_make_int(-1));
  unsigned char needle=(unsigned char)(bytev&0xFF);
  const unsigned char* p=e->blk->data+e->off;
  for(size_t i=(size_t)start;i<e->len;i++){
    if(p[i]==needle) return push_val(vm,_bc_make_int((int64_t)i));
  }
  return push_val(vm,_bc_make_int(-1));
}

/* ---- Encoding helpers ---- */

static int host_str_to_cstrz(struct VM* vm, int argc, Value* args){
  const char* s=NULL; size_t sl=0;
  if(argc!=1||expect_string(&args[0],&s,&sl)!=0) return -1;
  unsigned char* tmp=(unsigned char*)malloc(sl+1);
  if(!tmp) return -1;
  if(sl) memcpy(tmp,s,sl);
  tmp[sl]=0;
  Value v=_bc_make_bytes(tmp,sl+1);
  free(tmp);
  return push_val(vm,v);
}

static int host_bytes_cstrz_to_str(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0;
  if(argc!=1 && argc!=2) return -1;
  if(expect_bytes(&args[0],&b)!=0) return -1;
  if(argc==2 && expect_int(&args[1],&off)!=0) return -1;
  if(off<0) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off>bl) return -1;
  const unsigned char* p=_bc_bytes_data(b)+(size_t)off;
  size_t n=0;
  while((size_t)off+n<bl && p[n]!=0) n++;
  Value v=_bc_make_string((const char*)p,n);
  return push_val(vm,v);
}

static int host_str_to_utf16lez(struct VM* vm, int argc, Value* args){
  const char* s=NULL; size_t sl=0;
  if(argc!=1||expect_string(&args[0],&s,&sl)!=0) return -1;
  Value v=utf8_to_utf16lez(s,sl);
  if(v.type!=VAL_BYTES) return -1;
  return push_val(vm,v);
}

static int host_bytes_utf16lez_to_str(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0, maxu16=0;
  if(argc!=1 && argc!=2 && argc!=3) return -1;
  if(expect_bytes(&args[0],&b)!=0) return -1;
  if(argc>=2 && expect_int(&args[1],&off)!=0) return -1;
  if(argc==3 && expect_int(&args[2],&maxu16)!=0) return -1;
  if(off<0) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off>bl) return -1;
  if(((size_t)off)%2!=0) return -1;
  if(maxu16<=0) maxu16 = 0x7FFFFFFF;
  const unsigned char* p=_bc_bytes_data(b)+(size_t)off;
  size_t avail = bl-(size_t)off;
  Value v = utf16lez_to_utf8(p,avail,(size_t)maxu16);
  if(v.type!=VAL_STRING) return -1;
  return push_val(vm,v);
}

static int host_str_to_utf8_bytes(struct VM* vm, int argc, Value* args){
  const char* s=NULL; size_t sl=0;
  if(argc!=1||expect_string(&args[0],&s,&sl)!=0) return -1;
  Value v=_bc_make_bytes((const unsigned char*)s,sl);
  return push_val(vm,v);
}

static int host_bytes_utf8_to_str(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0, len=-1;
  if(argc!=1 && argc!=2 && argc!=3) return -1;
  if(expect_bytes(&args[0],&b)!=0) return -1;
  if(argc>=2 && expect_int(&args[1],&off)!=0) return -1;
  if(argc==3 && expect_int(&args[2],&len)!=0) return -1;
  if(off<0) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off>bl) return -1;
  size_t n = (len<0)? (bl-(size_t)off) : (size_t)len;
  if((size_t)off+n>bl) return -1;
  const char* p=(const char*)_bc_bytes_data(b)+(size_t)off;
  Value v=_bc_make_string(p,n);
  return push_val(vm,v);
}

/* ---- System helpers ---- */
static int host_sys_ptr_size(struct VM* vm, int argc, Value* args){
  (void)args; if(argc!=0) return -1;
  return push_val(vm,_bc_make_int((int64_t)sizeof(void*)));
}

static int host_sys_os_name(struct VM* vm, int argc, Value* args){
  (void)args; if(argc!=0) return -1;
#ifdef _WIN32
  const char* n="windows";
#else
  const char* n="linux";
#endif
  return push_val(vm,_bc_make_string(n,strlen(n)));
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

  /* FFI cleanup (symbols then libraries) */
  for (int i = 0; i < 256; i++) {
    if (h->ffi_syms[i].in_use) {
      if (h->ffi_syms[i].name) free(h->ffi_syms[i].name);
      memset(&h->ffi_syms[i], 0, sizeof(h->ffi_syms[i]));
    }
  }
  for (int i = 0; i < 64; i++) {
    if (h->ffi_libs[i].in_use) {
      if (h->ffi_libs[i].h) syslib_close(h->ffi_libs[i].h);
      if (h->ffi_libs[i].name) free(h->ffi_libs[i].name);
      memset(&h->ffi_libs[i], 0, sizeof(h->ffi_libs[i]));
    }
  }
  memset(h->hooks, 0, sizeof(h->hooks)); /* names borrowed from ffi table */

  /* managed memory cleanup */
  for (int i = 0; i < BCVM_MAX_MEM_HANDLES; i++) {
    if (h->mem[i].in_use) {
      MemHandleEnt *e = &h->mem[i];
      if (e->blk) {
        if (--e->blk->refcount <= 0) {
          free(e->blk->data);
          free(e->blk);
        }
      }
      memset(e, 0, sizeof(*e));
    }
  }

  /* runtime argv cleanup */
  if (h->rt_argv) {
    for (int i = 0; i < h->rt_argc; i++) {
      free(h->rt_argv[i]);
    }
    free(h->rt_argv);
    h->rt_argv = NULL;
    h->rt_argc = 0;
  }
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

static struct ProcEnt* find_proc(struct VM* vm, uint16_t proc_id) {
  if (!vm) return NULL;
  for (int i = 0; i < BCVM_MAX_PROCS; i++) {
    if (vm->procs[i].used == 1 && vm->procs[i].id == proc_id) return &vm->procs[i];
  }
  return NULL;
}

static void buf_append(char** b, size_t* len, size_t* cap, const char* s, size_t slen) {
  if (!s || slen == 0) return;
  size_t need = *len + slen + 1;
  if (need > *cap) {
    size_t ncap = (*cap == 0) ? 128 : (*cap * 3) / 2;
    while (ncap < need) ncap = (ncap * 3) / 2 + 16;
    char* nb = (char*)realloc(*b, ncap);
    if (!nb) return;
    *b = nb; *cap = ncap;
  }
  memcpy(*b + *len, s, slen);
  *len += slen;
  (*b)[*len] = '\0';
}

static void buf_append_cstr(char** b, size_t* len, size_t* cap, const char* s) {
  if (!s) return;
  buf_append(b, len, cap, s, strlen(s));
}

static void buf_append_bytes_hex(char** b, size_t* len, size_t* cap, const unsigned char* d, size_t n) {
  static const char* H = "0123456789abcdef";
  if (!d || n == 0) return;
  size_t need = *len + (n * 2) + 1;
  if (need > *cap) {
    size_t ncap = (*cap == 0) ? 128 : (*cap * 3) / 2;
    while (ncap < need) ncap = (ncap * 3) / 2 + 16;
    char* nb = (char*)realloc(*b, ncap);
    if (!nb) return;
    *b = nb; *cap = ncap;
  }
  for (size_t i = 0; i < n; i++) {
    unsigned char v = d[i];
    (*b)[(*len)++] = H[(v >> 4) & 0xF];
    (*b)[(*len)++] = H[v & 0xF];
  }
  (*b)[*len] = '\0';
}

static int host_print(struct VM *vm, int argc, struct Value *args) {
  /*
    PROC 2 print hook:
      - if PROC 2 is defined, print() calls PROC 2 with one argument: the
        rendered line (string). The call is fire-and-forget (return is discarded).
      - if PROC 2 is absent, print() writes to stdout.
  */
  struct ProcEnt* hook = find_proc(vm, 2);
  int use_hook = (hook != NULL) && (vm->print_hook_depth == 0);

  char* out = NULL;
  size_t out_len = 0, out_cap = 0;

  for (int i = 0; i < argc; i++) {
    if (i > 0) buf_append_cstr(&out, &out_len, &out_cap, " ");
    switch (args[i].type) {
    case VAL_STRING:
      buf_append(&out, &out_len, &out_cap, _bc_str_cstr(args[i].as.s), _bc_str_len(args[i].as.s));
      break;
    case VAL_INT: {
      char tmp[64];
      snprintf(tmp, sizeof(tmp), "%lld", (long long)args[i].as.i);
      buf_append_cstr(&out, &out_len, &out_cap, tmp);
    } break;
    case VAL_FLOAT: {
      char tmp[64];
      snprintf(tmp, sizeof(tmp), "%.9g", args[i].as.f);
      buf_append_cstr(&out, &out_len, &out_cap, tmp);
    } break;
    case VAL_BOOL:
      buf_append_cstr(&out, &out_len, &out_cap, args[i].as.b ? "true" : "false");
      break;
    case VAL_NIL:
      buf_append_cstr(&out, &out_len, &out_cap, "nil");
      break;
    case VAL_BYTES:
      /* represent bytes as hex in the hook path to keep transport safe */
      buf_append_cstr(&out, &out_len, &out_cap, "0x");
      if (args[i].as.by && args[i].as.by->data && args[i].as.by->len) {
        buf_append_bytes_hex(&out, &out_len, &out_cap, args[i].as.by->data, args[i].as.by->len);
      }
      break;
    default:
      buf_append_cstr(&out, &out_len, &out_cap, "?");
    }
  }
  buf_append_cstr(&out, &out_len, &out_cap, "\n");

  if (use_hook) {
    /* push arg and jump to PROC 2 (fire-and-forget) */
    if (vm->fp >= BCVM_MAX_FRAMES) { free(out); return -1; }

    Value v = _bc_make_string(out ? out : "", out ? out_len : 0);
    free(out);
    if (!vm_push(vm, v)) { value_free(&v); return -1; }

    uint32_t ret_off = (uint32_t)(vm->ip - vm->bc->code);
    struct CallFrame* fr = &vm->frames[vm->fp++];
    fr->proc_id = 2;
    fr->argc = 1;
    fr->base_sp = vm->sp - 1;
    fr->ret_off = ret_off;
    fr->caller_bc = vm->bc;
    fr->discard_ret = 1;

    vm->print_hook_depth++;
    if (hook->bc) { vm->bc = hook->bc; vm->code_end = vm->bc->code + vm->bc->code_size; }
    vm->ip = vm->bc->code + hook->addr;
    return 0;
  }

  /* default: write to stdout */
  if (out && out_len) fwrite(out, 1, out_len, stdout);
  free(out);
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
  /* Accept common loopback names/addresses. */
  if (STRCASECMP(host, "127.0.0.1") == 0 || STRCASECMP(host, "::1") == 0 || STRCASECMP(host, "localhost") == 0)
    return 0;
  fprintf(stderr, "[policy] network restricted to loopback\n");
  return -1;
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

// Non-throwing variants: never signal BCERR_HOSTCALL.
// They return a sentinel value on failure.
//
// NET_CONNECT_TRY(host:str, port:str) -> int socket_idx or -1
static int host_net_connect_try(struct VM *vm, int argc, struct Value *args) {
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

// NET_SEND_TRY(sock:int, data:str) -> int bytes_sent or -1
static int host_net_send_try(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_network(vm) != 0)
    return push_val(vm, _bc_make_int(-1));
  if (argc != 2 || args[0].type != VAL_INT || args[1].type != VAL_STRING)
    return push_val(vm, _bc_make_int(-1));
  int idx = (int)args[0].as.i;
  sock_t s;
  if (sock_get(vm->host, idx, &s) != 0)
    return push_val(vm, _bc_make_int(-1));
  int sent = 0;
  int rc = net_send(s, _bc_str_cstr(args[1].as.s), _bc_str_len(args[1].as.s), &sent);
  if (rc != 0)
    return push_val(vm, _bc_make_int(-1));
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

// NET_RECV_TRY(sock:int, maxlen:int) -> string data or "" on failure
static int host_net_poll(struct VM *vm, int argc, struct Value *args) {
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

static int host_net_recv_try(struct VM *vm, int argc, struct Value *args) {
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
  /* Non-throwing: failures push -1 (agent supervision loops must survive
     a busy port instead of crashing their polling procedure). */
  if (check_policy_network(vm) != 0)
    return push_val(vm, _bc_make_int(-1));
  if (argc < 2)
    return push_val(vm, _bc_make_int(-1));
  const char *host = "127.0.0.1";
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

static int host_net_accept(struct VM *vm, int argc, struct Value *args) {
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
static int host_str_find(struct VM *vm, int argc, struct Value *args) {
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

static int _root_prefix_ok(struct VM *vm, const char *real, const char *root) {
#ifdef _WIN32
  /* Case-insensitive compare on Windows */
  char rbuf[4096], rootbuf[4096];
  snprintf(rbuf, sizeof(rbuf), "%s", real);
  snprintf(rootbuf, sizeof(rootbuf), "%s", root);
  for (char *p = rootbuf; *p; ++p)
    if (*p == '\\') *p = '/';
  for (char *p = rbuf; *p; ++p)
    if (*p == '\\') *p = '/';
  for (char *p = rootbuf; *p; ++p) *p = (char)tolower((unsigned char)*p);
  for (char *p = rbuf; *p; ++p) *p = (char)tolower((unsigned char)*p);
  real = rbuf; root = rootbuf;
#endif
  size_t rl = strlen(root);
  if (rl > 0 && root[rl-1] == '/') rl--;
  if (strncmp(real, root, rl) == 0)
    return 0;
  return -1;
}

static int path_allowed(struct VM *vm, const char *path) {
  if (!vm->policy || !vm->policy->fs_root || !*vm->policy->fs_root)
    return 0; /* no root -> allow */
  char real[4096], root[4096];
  if (platform_realpath(vm->policy->fs_root, root, sizeof(root)) != 0)
    return -1;
  /* Direct case: the path exists. */
  if (platform_realpath(path, real, sizeof(real)) == 0) {
    if (_root_prefix_ok(vm, real, root) == 0) return 0;
    fprintf(stderr, "[policy] path outside FS_ROOT\n");
    return -1;
  }
  /* The path does not exist yet (e.g. creating a new file): validate the
     parent directory instead, so writes inside the jail are allowed. */
  char pathbuf[4096];
  snprintf(pathbuf, sizeof(pathbuf), "%s", path);
  char *sep = strrchr(pathbuf, '/');
  if (!sep) return -1; /* relative bare name with no parent info */
  *sep = '\0';
  if (!pathbuf[0]) { pathbuf[0] = '/'; pathbuf[1] = '\0'; }
  if (platform_realpath(pathbuf, real, sizeof(real)) != 0)
    return -1;
  if (_root_prefix_ok(vm, real, root) == 0) return 0;
  fprintf(stderr, "[policy] path outside FS_ROOT\n");
  return -1;
}

static int host_file_read(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_fs(vm) != 0)
    return -1;
  if (argc < 1 || argc > 2 || args[0].type != VAL_STRING)
    return -1;
  /* optional 2nd arg "soft": missing/unreadable file yields empty bytes
     instead of a host-call failure (races on /proc, permission checks) */
  int soft = (argc == 2 && args[1].type == VAL_INT && args[1].as.i != 0);
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0)
    return -1;
  FILE *f = fopen(path, "rb");
  if (!f)
    return soft ? push_val(vm, _bc_make_bytes((const unsigned char*)"", 0))
                : -1;
  size_t cap = 4096, len = 0;
  unsigned char *buf = (unsigned char *)malloc(cap);
  if (!buf) {
    fclose(f);
    return soft ? push_val(vm, _bc_make_bytes((const unsigned char*)"", 0))
                : -1;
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
        return soft
                   ? push_val(vm, _bc_make_bytes((const unsigned char*)"", 0))
                   : -1;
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

/* -------- Cross-platform FS helpers -------- */

// SYS_PLATFORM() -> "linux" / "windows"
static int host_sys_platform(struct VM *vm, int argc, struct Value *args) {
  (void)args;
  if (argc != 0) return -1;
#ifdef _WIN32
  return push_val(vm, _bc_make_string("windows", 7));
#else
  return push_val(vm, _bc_make_string("linux", 5));
#endif
}

// CWD() -> string
static int host_cwd(struct VM *vm, int argc, struct Value *args) {
  (void)args;
  if (argc != 0) return -1;
  if (check_policy_fs(vm) != 0) return -1;
  char buf[4096];
#ifdef _WIN32
  if (!_getcwd(buf, (int)sizeof(buf))) return -1;
#else
  if (!getcwd(buf, sizeof(buf))) return -1;
#endif
  struct Value v = _bc_make_string(buf, strlen(buf));
  return push_val(vm, v);
}

// CHDIR(path:string) -> int 1 on success, 0 on failure
static int host_chdir(struct VM *vm, int argc, struct Value *args) {
  if (argc != 1 || args[0].type != VAL_STRING) return -1;
  if (check_policy_fs(vm) != 0) return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0) return -1;
#ifdef _WIN32
  int rc = _chdir(path);
#else
  int rc = chdir(path);
#endif
  return push_val(vm, _bc_make_int(rc == 0 ? 1 : 0));
}

// DIR_LIST(path:string) -> string (one entry per line)
static int host_dir_list(struct VM *vm, int argc, struct Value *args) {
  if (argc != 1 || args[0].type != VAL_STRING) return -1;
  if (check_policy_fs(vm) != 0) return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0) return -1;

  char *out = NULL;
  size_t out_len = 0, out_cap = 0;

#ifdef _WIN32
  char pattern[4096];
  snprintf(pattern, sizeof(pattern), "%s\\*", path);
  WIN32_FIND_DATAA ffd;
  HANDLE h = FindFirstFileA(pattern, &ffd);
  if (h == INVALID_HANDLE_VALUE) {
    return push_val(vm, _bc_make_string("", 0));
  }
  do {
    const char *name = ffd.cFileName;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
    buf_append_cstr(&out, &out_len, &out_cap, name);
    buf_append_cstr(&out, &out_len, &out_cap, "\n");
  } while (FindNextFileA(h, &ffd));
  FindClose(h);
#else
  DIR *d = opendir(path);
  if (!d) {
    return push_val(vm, _bc_make_string("", 0));
  }
  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    const char *name = de->d_name;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
    buf_append_cstr(&out, &out_len, &out_cap, name);
    buf_append_cstr(&out, &out_len, &out_cap, "\n");
  }
  closedir(d);
#endif

  struct Value v = _bc_make_string(out ? out : "", out ? out_len : 0);
  free(out);
  return push_val(vm, v);
}

/* -------- Runtime argv support -------- */

void host_set_args(Host *h, int argc, const char* const* argv) {
  if (!h) return;
  if (h->rt_argv) {
    for (int i = 0; i < h->rt_argc; i++) free(h->rt_argv[i]);
    free(h->rt_argv);
    h->rt_argv = NULL;
    h->rt_argc = 0;
  }
  if (argc <= 0 || !argv) return;
  if (argc > 64) argc = 64;
  h->rt_argv = (char**)calloc((size_t)argc, sizeof(char*));
  if (!h->rt_argv) return;
  for (int i = 0; i < argc; i++) {
    h->rt_argv[i] = argv[i] ? strdup(argv[i]) : NULL;
  }
  h->rt_argc = argc;
}

// ARGC() -> int
static int host_argc(struct VM *vm, int argc, struct Value *args) {
  (void)args;
  if (argc != 0) return -1;
  return push_val(vm, _bc_make_int((int64_t)vm->host->rt_argc));
}

// ARGV(i:int) -> string
static int host_argv(struct VM *vm, int argc, struct Value *args) {
  if (argc != 1 || args[0].type != VAL_INT) return -1;
  int64_t i = args[0].as.i;
  if (i < 0 || i >= vm->host->rt_argc) return push_val(vm, _bc_make_string("", 0));
  const char *s = vm->host->rt_argv[i];
  if (!s) return push_val(vm, _bc_make_string("", 0));
  return push_val(vm, _bc_make_string(s, strlen(s)));
}

// ARGV_INT(i:int, default:int) -> int
static int host_argv_int(struct VM *vm, int argc, struct Value *args) {
  if (argc != 2 || args[0].type != VAL_INT || args[1].type != VAL_INT) return -1;
  int64_t i = args[0].as.i;
  int64_t defv = args[1].as.i;
  if (i < 0 || i >= vm->host->rt_argc) return push_val(vm, _bc_make_int(defv));
  const char *s = vm->host->rt_argv[i];
  if (!s) return push_val(vm, _bc_make_int(defv));
  char *end = NULL;
  long long v = strtoll(s, &end, 10);
  if (!end || end == s || *end != '\0') return push_val(vm, _bc_make_int(defv));
  return push_val(vm, _bc_make_int((int64_t)v));
}

// ARGS_SET_HEX(argc:int, joined_hex:string) -> int 1 on success
// joined_hex is a whitespace-separated list of hex-encoded UTF-8 tokens.
static int host_args_set_hex(struct VM *vm, int argc, struct Value *args) {
  if (argc != 2 || args[0].type != VAL_INT || args[1].type != VAL_STRING) return -1;
  int n = (int)args[0].as.i;
  if (n < 0 || n > 64) return -1;

  // free previous
  if (vm->host->rt_argv) {
    for (int i = 0; i < vm->host->rt_argc; i++) free(vm->host->rt_argv[i]);
    free(vm->host->rt_argv);
    vm->host->rt_argv = NULL;
    vm->host->rt_argc = 0;
  }

  const char *joined = _bc_str_cstr(args[1].as.s);
  // Copy joined to tokenize
 #ifdef _WIN32
  char *tmp = _strdup(joined ? joined : "");
 #else
  char *tmp = strdup(joined ? joined : "");
 #endif
  if (!tmp) return -1;
  char **outv = (char **)calloc((size_t)n, sizeof(char *));
  if (!outv) { free(tmp); return -1; }

  int idx = 0;
#ifdef _WIN32
  char *ctx = NULL;
  char *tok = strtok_s(tmp, " \t\r\n", &ctx);
  while (tok && idx < n) {
    size_t tl = strlen(tok);
    if ((tl & 1) == 0) {
      size_t bl = tl / 2;
      unsigned char *buf = (unsigned char *)malloc(bl + 1);
      if (buf) {
        for (size_t j = 0; j < bl; j++) {
          unsigned int x = 0;
          sscanf(tok + (j * 2), "%2x", &x);
          buf[j] = (unsigned char)x;
        }
        buf[bl] = 0;
        outv[idx++] = (char *)buf;
      }
    }
    tok = strtok_s(NULL, " \t\r\n", &ctx);
  }
#else
  char *save = NULL;
  for (char *tok = strtok_r(tmp, " \t\r\n", &save);
       tok && idx < n;
       tok = strtok_r(NULL, " \t\r\n", &save)) {
    size_t tl = strlen(tok);
    if ((tl & 1) != 0) { /* invalid hex */ continue; }
    size_t bl = tl / 2;
    unsigned char *buf = (unsigned char *)malloc(bl + 1);
    if (!buf) continue;
    for (size_t j = 0; j < bl; j++) {
      unsigned int x = 0;
      sscanf(tok + (j * 2), "%2x", &x);
      buf[j] = (unsigned char)x;
    }
    buf[bl] = 0;
    outv[idx++] = (char *)buf;
  }
#endif
  free(tmp);

  vm->host->rt_argc = idx;
  vm->host->rt_argv = outv;
  return push_val(vm, _bc_make_int(1));
}

static int host_http_request(struct VM *vm, int argc, struct Value *args) {
#ifndef BCVM_HAVE_CURL
  (void)vm; (void)argc; (void)args;
  /* HTTP hostcalls require libcurl; build with -DBCVM_ENABLE_CURL=ON and ensure CURL is found. */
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
    buf = (const uint8_t *)args[2].as.s->data;
    len = args[2].as.s->len;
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
static int host_proc_clear(struct VM *vm, int argc, struct Value *args) {
  if (argc != 2 || args[0].type != VAL_INT || args[1].type != VAL_INT) return -1;
  int64_t lo = args[0].as.i, hi = args[1].as.i;
  if (lo < 0 || hi < lo || hi > 0xFFFF) return -1;
  int removed = bcvm_proc_clear(vm, (uint16_t)lo, (uint16_t)hi);
  return push_val(vm, _bc_make_int((int64_t)removed));
}

/* ERRSTR(err:int) -> human-readable error name (bcvm_errstr table). */
static int host_errstr(struct VM *vm, int argc, struct Value *args) {
  (void)vm;
  if (argc != 1 || args[0].type != VAL_INT) return -1;
  const char* s = bcvm_errstr((int)args[0].as.i);
  struct Value v = _bc_make_string(s ? s : "unknown error", strlen(s ? s : "unknown error"));
  return push_val(vm, v);
}

/* ===== VM introspection (long-run audit view) ===== */

/* Growing text buffer used to build the introspection reports. */
typedef struct IbBuf { char* p; size_t len; size_t cap; int oom; } IbBuf;

static void ib_put(IbBuf* b, size_t need) {
  if (b->oom) return;
  size_t nlen = b->len + need + 64;
  if (nlen > 65536) { b->oom = 1; return; } /* hard report cap */
  if (nlen > b->cap) {
    size_t ncap = b->cap ? b->cap * 2 : 512;
    while (ncap < nlen) ncap *= 2;
    char* np = (char*)realloc(b->p, ncap);
    if (!np) { b->oom = 1; return; }
    b->p = np; b->cap = ncap;
  }
}

static void ib_str(IbBuf* b, const char* s) {
  size_t l = strlen(s);
  ib_put(b, l);
  if (b->oom) return;
  memcpy(b->p + b->len, s, l);
  b->len += l;
}

static void ib_line(IbBuf* b, const char* fmt, ...) {
  char tmp[128];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if ((size_t)n >= sizeof(tmp)) n = sizeof(tmp) - 1;
  ib_str(b, tmp);
}

static void ib_fourcc(IbBuf* b, uint32_t v) {
  char t[5];
  t[0] = (char)((v >> 24) & 0xFF); t[1] = (char)((v >> 16) & 0xFF);
  t[2] = (char)((v >> 8) & 0xFF);  t[3] = (char)(v & 0xFF);
  t[4] = 0;
  ib_str(b, t);
}

static void ib_finish(struct VM* vm, IbBuf* b) {
  if (b->oom) {
    free(b->p);
    push_val(vm, _bc_make_string("introspect: report too large\n", 30));
    return;
  }
  if (!b->p) { /* empty report (e.g. no entries in the requested scope) */
    push_val(vm, _bc_make_string("", 0));
    return;
  }
  Value v = _bc_make_string(b->p, b->len);
  free(b->p);
  push_val(vm, v);
}

/* counts of in_use slots, shared by the stat line */
static size_t ib_count_socks(Host* h) {
  size_t n = 0;
  for (int i = 0; i < BCVM_MAX_SOCKETS; i++)
    if (h->sockets[i].in_use) n++;
  return n;
}

static int host_vm_introspect(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_INT) return -1;
  int what = (int)args[0].as.i;
  Host* h = vm->host;
  IbBuf b = {0};

  if (what == 0) { /* one-line state summary */
    int pu = 0, pt = 0;
    for (int i = 0; i < BCVM_MAX_PROCS; i++) {
      if (vm->procs[i].used == 1) pu++;
      else if (vm->procs[i].used == 2) pt++;
    }
    int mu = 0;
    size_t mb = 0;
    for (int i = 0; i < BCVM_MAX_MEM_HANDLES; i++)
      if (h->mem[i].in_use) { mu++; mb += h->mem[i].len; }
    int fsyms = 0;
    for (int i = 0; i < 256; i++) if (h->ffi_syms[i].in_use) fsyms++;
    int cfgn = 0;
    for (struct CfgEnt* e = vm->cfg_head; e; e = e->next) cfgn++;
    int hkn = 0;
    for (int i = 0; i < BCVM_MAX_HOOKS; i++) if (h->hooks[i].in_use) hkn++;
    ib_line(&b, "sp=%d fp=%d procs=%d/%d tomb=%d", vm->sp, vm->fp, pu,
            BCVM_MAX_PROCS, pt);
    ib_line(&b, " mem=%d bytes=%zu scope=%d", mu, mb, h->mem_scope);
    ib_line(&b, " socks=%d/%d ffisyms=%d/%d hooks=%d cfg=%d err=%d\n", (int)ib_count_socks(h),
            BCVM_MAX_SOCKETS, fsyms, 256, hkn, cfgn, vm->last_error);
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 1) { /* loaded procedures */
    for (int i = 0; i < BCVM_MAX_PROCS; i++) {
      struct ProcEnt* e = &vm->procs[i];
      if (e->used != 1) continue;
      ib_line(&b, "proc %u argc=%u addr=%u", e->id, e->argc, e->addr);
      ib_str(&b, e->bc && e->bc != vm->bc ? " mod" : "");
      ib_str(&b, e->owned_bc ? " own" : "");
      ib_str(&b, "\n");
    }
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 2) { /* managed memory blocks */
    for (int i = 0; i < BCVM_MAX_MEM_HANDLES; i++) {
      MemHandleEnt* e = &h->mem[i];
      if (!e->in_use) continue;
      ib_line(&b, "mem %d off=%zu len=%zu persist=%d scope=%d\n",
              i, e->off, e->len, e->persistent, e->scope);
    }
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 3) { /* sockets */
    for (int i = 0; i < BCVM_MAX_SOCKETS; i++) {
      if (!h->sockets[i].in_use) continue;
      ib_line(&b, "sock %d fd=%d open\n", i, (int)h->sockets[i].s);
    }
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 4) { /* config store entries */
    for (struct CfgEnt* e = vm->cfg_head; e; e = e->next) {
      ib_str(&b, "cfg ");
      ib_fourcc(&b, e->cat);
      ib_str(&b, ".");
      ib_fourcc(&b, e->key);
      if (e->val.type == VAL_INT)
        ib_line(&b, " i=%lld\n", (long long)e->val.as.i);
      else if (e->val.type == VAL_STRING)
        ib_line(&b, " s len=%zu\n", _bc_str_len(e->val.as.s));
      else if (e->val.type == VAL_BYTES)
        ib_line(&b, " b len=%zu\n", _bc_bytes_len(e->val.as.by));
      else
        ib_str(&b, " nil\n");
    }
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 5) { /* non-nil globals, with a short preview */
    for (int i = 0; i < BCVM_MAX_GLOBALS; i++) {
      Value* g = &vm->globals[i];
      if (g->type == VAL_NIL) continue;
      if (g->type == VAL_INT) {
        ib_line(&b, "glb %d i=%lld\n", i, (long long)g->as.i);
      } else if (g->type == VAL_STRING) {
        size_t l = _bc_str_len(g->as.s);
        char tmp[40];
        size_t pv = l < 24 ? l : 24;
        memcpy(tmp, _bc_str_cstr(g->as.s), pv);
        tmp[pv] = 0;
        ib_line(&b, "glb %d s len=%zu \"", i, l);
        ib_str(&b, tmp);
        ib_str(&b, l > 24 ? "...\"\n" : "\"\n");
      } else if (g->type == VAL_BYTES) {
        ib_line(&b, "glb %d b len=%zu\n", i, _bc_bytes_len(g->as.by));
      } else if (g->type == VAL_BOOL) {
        ib_line(&b, "glb %d bool=%d\n", i, g->as.b);
      } else {
        ib_line(&b, "glb %d float=%g\n", i, g->as.f);
      }
    }
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 6) { /* resolved FFI symbols */
    for (int i = 0; i < 256; i++) {
      FfiSymEnt* s = &h->ffi_syms[i];
      if (!s->in_use) continue;
      const char* lib = (s->lib_idx < 64 && h->ffi_libs[s->lib_idx].in_use)
                            ? h->ffi_libs[s->lib_idx].name : "?";
      ib_line(&b, "ffi %d %s:%s\n", i, lib, s->name ? s->name : "?");
    }
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 7) { /* installed FFI dispatch hooks */
    for (int i = 0; i < BCVM_MAX_HOOKS; i++) {
      HookEnt* k = &h->hooks[i];
      if (!k->in_use) continue;
      const char* lib = (k->sidx >= 0 && k->sidx < 256 &&
                         h->ffi_syms[k->sidx].in_use &&
                         h->ffi_syms[k->sidx].lib_idx < 64 &&
                         h->ffi_libs[h->ffi_syms[k->sidx].lib_idx].in_use)
                            ? h->ffi_libs[h->ffi_syms[k->sidx].lib_idx].name : "?";
      ib_line(&b, "hook %d %s:%s -> proc %u depth=%d\n", i + 1, lib,
              k->name ? k->name : "?", (unsigned)k->proc_id, k->depth);
    }
    ib_finish(vm, &b);
    return 0;
  }
  return -1;
}

/* ===== VM checkpoints ===== */

static int host_vm_ckpt_push(struct VM *vm, int argc, struct Value *args) {
  uint8_t flags = 0; /* 0 => ALL */
  if (argc > 1) return -1;
  if (argc == 1) {
    if (args[0].type == VAL_INT) {
      flags = (uint8_t)(args[0].as.i & 0xFF);
    } else if (args[0].type == VAL_BOOL) {
      flags = args[0].as.b ? 0 : 0; /* bool doesn't make sense; treat as ALL */
    } else if (args[0].type == VAL_NIL) {
      flags = 0;
    } else {
      set_error(vm, BCERR_TYPE);
      if (vm->sp >= BCVM_MAX_STACK) return -1;
      vm->stack[vm->sp++] = _bc_make_int(0);
      return 0;
    }
  }

  uint32_t id = vm_ckpt_push(vm, flags);
  if (vm->sp >= BCVM_MAX_STACK) return -1;
  vm->stack[vm->sp++] = _bc_make_int((int64_t)id);
  return 0;
}

static int host_vm_ckpt_commit(struct VM *vm, int argc, struct Value *args) {
  if (argc > 1) return -1;
  uint32_t id = 0;
  if (argc == 1) {
    if (args[0].type == VAL_INT) id = (uint32_t)args[0].as.i;
    else if (args[0].type == VAL_NIL) id = 0;
    else { set_error(vm, BCERR_TYPE); id = 0xFFFFFFFFu; }
  }
  int rc = 0;
  if (id == 0xFFFFFFFFu) rc = -1; else rc = vm_ckpt_commit(vm, id);
  int err = (rc == 0) ? 0 : (vm->last_error ? vm->last_error : BCERR_HOSTCALL);
  if (vm->sp >= BCVM_MAX_STACK) return -1;
  vm->stack[vm->sp++] = _bc_make_int((int64_t)err);
  return 0;
}

static int host_vm_ckpt_rollback(struct VM *vm, int argc, struct Value *args) {
  if (argc > 1) return -1;
  uint32_t id = 0;
  if (argc == 1) {
    if (args[0].type == VAL_INT) id = (uint32_t)args[0].as.i;
    else if (args[0].type == VAL_NIL) id = 0;
    else { set_error(vm, BCERR_TYPE); id = 0xFFFFFFFFu; }
  }
  int rc = 0;
  if (id == 0xFFFFFFFFu) rc = -1; else rc = vm_ckpt_rollback(vm, id);
  int err = (rc == 0) ? 0 : (vm->last_error ? vm->last_error : BCERR_HOSTCALL);
  if (vm->sp >= BCVM_MAX_STACK) return -1;
  vm->stack[vm->sp++] = _bc_make_int((int64_t)err);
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
  case HOST_NET_CONNECT_TRY:
    rc = host_net_connect_try(vm, argc, args);
    break;
  case HOST_NET_SEND:
    rc = host_net_send(vm, argc, args);
    break;
  case HOST_NET_SEND_TRY:
    rc = host_net_send_try(vm, argc, args);
    break;
  case HOST_NET_RECV:
    rc = host_net_recv(vm, argc, args);
    break;
  case HOST_NET_RECV_TRY:
    rc = host_net_recv_try(vm, argc, args);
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
  case HOST_NET_POLL:
    rc = host_net_poll(vm, argc, args);
    break;
  case HOST_HTTP_REQUEST:
    rc = host_http_request(vm, argc, args);
    break;
  case HOST_PROC_IMPORT:
    rc = host_proc_import(vm, argc, args);
    break;
  case HOST_PROC_CLEAR:
    rc = host_proc_clear(vm, argc, args);
    break;
  case HOST_ERRSTR:
    rc = host_errstr(vm, argc, args);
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
  case HOST_SYS_PLATFORM:
    rc = host_sys_platform(vm, argc, args);
    break;
  case HOST_CWD:
    rc = host_cwd(vm, argc, args);
    break;
  case HOST_CHDIR:
    rc = host_chdir(vm, argc, args);
    break;
  case HOST_DIR_LIST:
    rc = host_dir_list(vm, argc, args);
    break;
  case HOST_ARGC:
    rc = host_argc(vm, argc, args);
    break;
  case HOST_ARGV:
    rc = host_argv(vm, argc, args);
    break;
  case HOST_ARGV_INT:
    rc = host_argv_int(vm, argc, args);
    break;
  case HOST_ARGS_SET_HEX:
    rc = host_args_set_hex(vm, argc, args);
    break;
  case HOST_BYTES_NEW:
    rc = host_bytes_new(vm, argc, args);
    break;
  case HOST_BYTES_LEN:
    rc = host_bytes_len(vm, argc, args);
    break;
  case HOST_BYTES_SLICE:
    rc = host_bytes_slice(vm, argc, args);
    break;
  case HOST_BYTES_RESIZE:
    rc = host_bytes_resize(vm, argc, args);
    break;
  case HOST_BYTES_FILL:
    rc = host_bytes_fill(vm, argc, args);
    break;
  case HOST_BYTES_COPY:
    rc = host_bytes_copy(vm, argc, args);
    break;
  case HOST_BYTES_CONCAT:
    rc = host_bytes_concat(vm, argc, args);
    break;
  case HOST_BYTES_TO_HEX:
    rc = host_bytes_to_hex(vm, argc, args);
    break;
  case HOST_BYTES_FROM_HEX:
    rc = host_bytes_from_hex(vm, argc, args);
    break;
  case HOST_BYTES_GET_LE:
    rc = host_bytes_get_le(vm, argc, args);
    break;
  case HOST_BYTES_SET_LE:
    rc = host_bytes_set_le(vm, argc, args);
    break;
  case HOST_BYTES_EQ:
    rc = host_bytes_eq(vm, argc, args);
    break;
  case HOST_BYTES_CMP:
    rc = host_bytes_cmp(vm, argc, args);
    break;
  case HOST_BYTES_FIND:
    rc = host_bytes_find(vm, argc, args);
    break;
  case HOST_BYTES_FIND_BYTE:
    rc = host_bytes_find_byte(vm, argc, args);
    break;
  case HOST_BYTES_XOR:
    rc = host_bytes_xor(vm, argc, args);
    break;
  case HOST_BYTES_AND:
    rc = host_bytes_and(vm, argc, args);
    break;
  case HOST_BYTES_OR:
    rc = host_bytes_or(vm, argc, args);
    break;
  case HOST_BYTES_PACK_LE:
    rc = host_bytes_pack_le(vm, argc, args);
    break;
  case HOST_BYTES_APPEND_LE:
    rc = host_bytes_append_le(vm, argc, args);
    break;
  case HOST_MEM_SCOPE_PUSH:
    rc = host_mem_scope_push(vm, argc, args);
    break;
  case HOST_MEM_SCOPE_POP:
    rc = host_mem_scope_pop(vm, argc, args);
    break;
  case HOST_MEM_NEW:
    rc = host_mem_new(vm, argc, args);
    break;
  case HOST_MEM_PIN:
    rc = host_mem_pin(vm, argc, args);
    break;
  case HOST_MEM_PIN_PERSIST:
    rc = host_mem_pin_persist(vm, argc, args);
    break;
  case HOST_MEM_UNPIN:
    rc = host_mem_unpin(vm, argc, args);
    break;
  case HOST_MEM_PTR:
    rc = host_mem_ptr(vm, argc, args);
    break;
  case HOST_MEM_SIZE:
    rc = host_mem_size(vm, argc, args);
    break;
  case HOST_MEM_SLICE:
    rc = host_mem_slice(vm, argc, args);
    break;
  case HOST_MEM_TO_BYTES:
    rc = host_mem_to_bytes(vm, argc, args);
    break;
  case HOST_MEM_READ:
    rc = host_mem_read(vm, argc, args);
    break;
  case HOST_MEM_WRITE:
    rc = host_mem_write(vm, argc, args);
    break;
  case HOST_MEM_GET_LE:
    rc = host_mem_get_le(vm, argc, args);
    break;
  case HOST_MEM_SET_LE:
    rc = host_mem_set_le(vm, argc, args);
    break;
  case HOST_MEM_PROMOTE:
    rc = host_mem_promote(vm, argc, args);
    break;
  case HOST_MEM_FILL:
    rc = host_mem_fill(vm, argc, args);
    break;
  case HOST_MEM_COPY:
    rc = host_mem_copy(vm, argc, args);
    break;
  case HOST_MEM_COMPARE:
    rc = host_mem_compare(vm, argc, args);
    break;
  case HOST_MEM_FIND_BYTE:
    rc = host_mem_find_byte(vm, argc, args);
    break;
  case HOST_STR_TO_CSTRZ:
    rc = host_str_to_cstrz(vm, argc, args);
    break;
  case HOST_BYTES_CSTRZ_TO_STR:
    rc = host_bytes_cstrz_to_str(vm, argc, args);
    break;
  case HOST_STR_TO_UTF16LEZ:
    rc = host_str_to_utf16lez(vm, argc, args);
    break;
  case HOST_BYTES_UTF16LEZ_TO_STR:
    rc = host_bytes_utf16lez_to_str(vm, argc, args);
    break;
  case HOST_STR_TO_UTF8_BYTES:
    rc = host_str_to_utf8_bytes(vm, argc, args);
    break;
  case HOST_BYTES_UTF8_TO_STR:
    rc = host_bytes_utf8_to_str(vm, argc, args);
    break;
  case HOST_FFI_IMPORT:
    rc = host_ffi_import(vm, argc, args);
    break;
  case HOST_HOOK_INSTALL:
    rc = host_hook_install(vm, argc, args);
    break;
  case HOST_HOOK_REMOVE:
    rc = host_hook_remove(vm, argc, args);
    break;
  case HOST_FFI_CALL:
    rc = host_ffi_call(vm, argc, args);
    break;
  case HOST_FFI_LAST_ERR:
    rc = host_ffi_last_err(vm, argc, args);
    break;
  case HOST_FFI_CLEAR_ERR:
    rc = host_ffi_clear_err(vm, argc, args);
    break;
  case HOST_FFI_CLOSE_LIB:
    rc = host_ffi_close_lib(vm, argc, args);
    break;
  case HOST_VM_INTROSPECT:
    rc = host_vm_introspect(vm, argc, args);
    break;
  case HOST_VM_CKPT_PUSH:
    rc = host_vm_ckpt_push(vm, argc, args);
    break;
  case HOST_VM_CKPT_COMMIT:
    rc = host_vm_ckpt_commit(vm, argc, args);
    break;
  case HOST_VM_CKPT_ROLLBACK:
    rc = host_vm_ckpt_rollback(vm, argc, args);
    break;
  case HOST_SYS_PTR_SIZE:
    rc = host_sys_ptr_size(vm, argc, args);
    break;
  case HOST_SYS_OS_NAME:
    rc = host_sys_os_name(vm, argc, args);
    break;
  }
  /* Release the argument values borrowed above - they were popped off the
     VM stack, so nobody else frees them. Without this loop every hostcall
     with a fresh string/bytes argument leaks one reference, which kills
     long-running beacons (measured ~9 values/beacon cycle in the agent). */
  for (int i = 0; i < argc; i++) {
    value_free(&args[i]);
  }
  return rc;
}
