#ifndef BCVM_HOST_INTERNAL_H
#define BCVM_HOST_INTERNAL_H
/* host_internal.h: shared internals of the hostcall layer.
 *
 * The hostcall layer is split by domain across src/host_*.c files; this
 * header is where they meet:
 * - the complete `struct Host` (internal state: sockets, managed memory,
 *   FFI caches, hooks, runtime argv) and the internal table typedefs
 * - the small value/argument helpers every hostcall translator uses
 * - the shared plumbing functions (pop_args/push_val, policy checks,
 *   buffers, the process-stream table) and the hostcall translators
 *   themselves, which the dispatcher (host.c, host_call) references.
 *
 * Not installed, not public: include/host.h is the public API.
 */

#include "host.h"
#include "bytecode.h"
#include "platform.h"
#include "policy.h"
#include "vm_internal.h"
#include "debug.h"
#include "syslib.h"
#include "bbuf.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Max arguments marshalled to one native FFI call. Win32 workhorses like
 * CreateServiceW (13) / ChangeServiceConfigW (11) / LogonUser... live above
 * the historical 10-arg cap; 16 covers the widest signatures we want to
 * script (the marshalling buffer and the guarded dispatch switch are sized
 * from this constant). */
#define BCVM_FFI_MAX_ARGS 16

#ifdef BCVM_HAVE_CURL
#include <curl/curl.h>
#endif

/* WinHTTP backend for HTTP_REQUEST on Windows builds without libcurl
   (src/host_http_win.c). Same contract as the curl backend. */
#if defined(_WIN32) && defined(BCVM_HAVE_WINHTTP)
int http_simple_request_win(const char *method, const char *url,
                            const unsigned char *body, size_t body_len,
                            const char *extra_headers, int insecure_tls,
                            long *status_out, unsigned char **out_body,
                            size_t *out_len);
#endif
int push_val(struct VM *vm, struct Value v);
Value _bc_make_bytes(const void* data, size_t len);
Value _bc_make_string(const char* s, size_t len);
size_t _bc_bytes_len(const BcBytes* b);
const unsigned char* _bc_bytes_data(const BcBytes* b);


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

/* Managed-memory handle table. Each entry is a VM-visible window onto a
 * refcounted MemBlock (mem.new / FFI wrapper buffers / chunk buffers).
 * 256 proved too tight for long-lived agents running leaky jobs (a single
 * cred-hunting scan over a real filesystem exhausted it): raise to 4096
 * (static cost ~64 o per entry, negligible) and keep fixing job leaks. */
#define BCVM_MAX_MEM_HANDLES 4096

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

static inline int64_t v_as_i64(const Value* v, int* ok){
  if (!v) { if(ok) *ok=0; return 0; }
  if (v->type == VAL_INT) { if(ok) *ok=1; return v->as.i; }
  if (v->type == VAL_BOOL) { if(ok) *ok=1; return v->as.b ? 1 : 0; }
  if(ok) *ok=0;
  return 0;
}

/* Parse the fixed-arity argument lists shared by most HOST_* translators.
   spec has one character per expected argument, matched against the out
   pointers passed as varargs, in order:
     'i' int64_t*          -> expect_int   (INT or BOOL accepted)
     'b' const BcBytes**   -> expect_bytes
     's' const char** + optional size_t* length -> expect_string
   Returns 0 when argc == strlen(spec) and every argument matches, -1
   otherwise - the same contract as the hand-written prologues it replaces
   (a hostcall type error). Implemented once in host.c (not inlined here:
   under LTO an inlined copy per call site re-duplicates the body and
   grows the Release binary). */
int hargs(int argc, const Value *a, const char *spec, ...);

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



/* case-insensitive compare, platform spelling */
#ifdef _WIN32
#define STRCASECMP _stricmp
#else
#define STRCASECMP strcasecmp
#endif


/* shared plumbing (host.c) */
void proc_free(int handle);
int proc_alloc_slot(void);
ProcStreamEnt *proc_get(int handle);
int pop_args(struct VM *vm, int argc, struct Value *out);
int push_val(struct VM *vm, struct Value v);
struct ProcEnt *find_proc(struct VM *vm, uint16_t proc_id);
int check_policy_process(struct VM *vm);
int check_policy_network(struct VM *vm);
int check_policy_fs(struct VM *vm);

/* socket / websocket slot tables (host.c) */
int sock_alloc(Host *h);
int sock_store(Host *h, sock_t s);
int sock_get(Host *h, int idx, sock_t *out);
void sock_free(Host *h, int idx);
int ws_alloc(Host *h);
int ws_get(Host *h, int idx, sock_t *out);
void ws_free(Host *h, int idx);

/* host RNG (used by NET poll jitter) */
static inline uint64_t rng_next(Host *h) {
  uint64_t x = h->rng_state;
  if (x == 0) x = 0x9E3779B97F4A7C15ull;
  x ^= x >> 12;
  x ^= x << 25;
  x ^= x >> 27;
  h->rng_state = x;
  return x * 2685821657736338717ull;
}


/* hostcall translators (src/host_*.c), called by host_call() in src/host.c */
int host_argc(struct VM *vm, int argc, Value *args);
int host_args_set_hex(struct VM *vm, int argc, Value *args);
int host_argv(struct VM *vm, int argc, Value *args);
int host_argv_int(struct VM *vm, int argc, Value *args);
int host_bytes_and(struct VM *vm, int argc, Value *args);
int host_bytes_append_le(struct VM *vm, int argc, Value *args);
int host_bytes_cmp(struct VM *vm, int argc, Value *args);
int host_bytes_concat(struct VM *vm, int argc, Value *args);
int host_bytes_copy(struct VM *vm, int argc, Value *args);
int host_bytes_cstrz_to_str(struct VM *vm, int argc, Value *args);
int host_bytes_eq(struct VM *vm, int argc, Value *args);
int host_bytes_fill(struct VM *vm, int argc, Value *args);
int host_bytes_find(struct VM *vm, int argc, Value *args);
int host_bytes_find_byte(struct VM *vm, int argc, Value *args);
int host_bytes_from_hex(struct VM *vm, int argc, Value *args);
int host_bytes_get_le(struct VM *vm, int argc, Value *args);
int host_bytes_len(struct VM *vm, int argc, Value *args);
int host_bytes_new(struct VM *vm, int argc, Value *args);
int host_bytes_or(struct VM *vm, int argc, Value *args);
int host_bytes_pack_le(struct VM *vm, int argc, Value *args);
int host_bytes_resize(struct VM *vm, int argc, Value *args);
int host_bytes_set_le(struct VM *vm, int argc, Value *args);
int host_bytes_slice(struct VM *vm, int argc, Value *args);
int host_bytes_to_hex(struct VM *vm, int argc, Value *args);
int host_bytes_utf16lez_to_str(struct VM *vm, int argc, Value *args);
int host_bytes_utf8_to_str(struct VM *vm, int argc, Value *args);
int host_bytes_xor(struct VM *vm, int argc, Value *args);
int host_chdir(struct VM *vm, int argc, Value *args);
int host_cwd(struct VM *vm, int argc, Value *args);
int host_dir_list(struct VM *vm, int argc, Value *args);
int host_disk_info(struct VM *vm, int argc, Value *args);
int host_errstr(struct VM *vm, int argc, Value *args);
int host_ffi_call(struct VM *vm, int argc, Value *args);
int host_ffi_clear_err(struct VM *vm, int argc, Value *args);
int host_ffi_close_lib(struct VM *vm, int argc, Value *args);
int host_ffi_set_addr(struct VM *vm, int argc, Value *args);
int host_ffi_call_addr(struct VM *vm, int argc, Value *args);
int host_ffi_import(struct VM *vm, int argc, Value *args);
int host_ffi_last_err(struct VM *vm, int argc, Value *args);
int host_file_create(struct VM *vm, int argc, Value *args);
int host_file_exists(struct VM *vm, int argc, Value *args);
int host_file_read(struct VM *vm, int argc, Value *args);
int host_file_write(struct VM *vm, int argc, Value *args);
int host_file_stat(struct VM *vm, int argc, Value *args);
int host_hook_install(struct VM *vm, int argc, Value *args);
int host_hook_remove(struct VM *vm, int argc, Value *args);
int host_http_request(struct VM *vm, int argc, Value *args);
int host_mem_compare(struct VM *vm, int argc, Value *args);
int host_mem_copy(struct VM *vm, int argc, Value *args);
int host_mem_fill(struct VM *vm, int argc, Value *args);
int host_mem_find_byte(struct VM *vm, int argc, Value *args);
int host_mem_get_le(struct VM *vm, int argc, Value *args);
int host_mem_new(struct VM *vm, int argc, Value *args);
int host_mem_pin(struct VM *vm, int argc, Value *args);
int host_mem_pin_persist(struct VM *vm, int argc, Value *args);
int host_mem_promote(struct VM *vm, int argc, Value *args);
int host_mem_ptr(struct VM *vm, int argc, Value *args);
int host_mem_read(struct VM *vm, int argc, Value *args);
int host_mem_scope_pop(struct VM *vm, int argc, Value *args);
int host_mem_scope_push(struct VM *vm, int argc, Value *args);
int host_mem_set_le(struct VM *vm, int argc, Value *args);
int host_mem_size(struct VM *vm, int argc, Value *args);
int host_mem_slice(struct VM *vm, int argc, Value *args);
int host_mem_to_bytes(struct VM *vm, int argc, Value *args);
int host_mem_unpin(struct VM *vm, int argc, Value *args);
int host_mem_write(struct VM *vm, int argc, Value *args);
int host_net_accept(struct VM *vm, int argc, Value *args);
int host_net_close(struct VM *vm, int argc, Value *args);
int host_net_connect(struct VM *vm, int argc, Value *args);
int host_net_connect_try(struct VM *vm, int argc, Value *args);
int host_net_listen(struct VM *vm, int argc, Value *args);
int host_net_poll(struct VM *vm, int argc, Value *args);
int host_net_recv(struct VM *vm, int argc, Value *args);
int host_net_recv_try(struct VM *vm, int argc, Value *args);
int host_net_recv_bytes(struct VM *vm, int argc, Value *args);
int host_net_send(struct VM *vm, int argc, Value *args);
int host_net_send_try(struct VM *vm, int argc, Value *args);
int host_print(struct VM *vm, int argc, Value *args);
int host_proc_clear(struct VM *vm, int argc, Value *args);
int host_gbl_clear(struct VM *vm, int argc, Value *args);
int host_proc_exec(struct VM *vm, int argc, Value *args);
int host_proc_import(struct VM *vm, int argc, Value *args);
int host_proc_run_capture(struct VM *vm, int argc, Value *args);
int host_proc_run_stream_close(struct VM *vm, int argc, Value *args);
int host_proc_run_stream_open(struct VM *vm, int argc, Value *args);
int host_proc_run_stream_read(struct VM *vm, int argc, Value *args);
int host_random_f01(struct VM *vm, int argc, Value *args);
int host_random_int(struct VM *vm, int argc, Value *args);
int host_re_match(struct VM *vm, int argc, Value *args);
int host_re_replace(struct VM *vm, int argc, Value *args);
int host_sleep_ms(struct VM *vm, int argc, Value *args);
int host_str_between(struct VM *vm, int argc, Value *args);
int host_str_contains(struct VM *vm, int argc, Value *args);
int host_str_endswith(struct VM *vm, int argc, Value *args);
int host_str_find(struct VM *vm, int argc, Value *args);
int host_str_replace(struct VM *vm, int argc, Value *args);
int host_str_startswith(struct VM *vm, int argc, Value *args);
int host_str_to_cstrz(struct VM *vm, int argc, Value *args);
int host_str_to_utf16lez(struct VM *vm, int argc, Value *args);
int host_str_to_utf8_bytes(struct VM *vm, int argc, Value *args);
int host_strlen_fn(struct VM *vm, int argc, Value *args);
int host_sys_os_name(struct VM *vm, int argc, Value *args);
int host_sys_platform(struct VM *vm, int argc, Value *args);
int host_sys_ptr_size(struct VM *vm, int argc, Value *args);
int host_time_ms(struct VM *vm, int argc, Value *args);
int host_vm_ckpt_commit(struct VM *vm, int argc, Value *args);
int host_vm_ckpt_push(struct VM *vm, int argc, Value *args);
int host_vm_ckpt_rollback(struct VM *vm, int argc, Value *args);
int host_vm_introspect(struct VM *vm, int argc, Value *args);
int host_ws_close(struct VM *vm, int argc, Value *args);
int host_ws_connect(struct VM *vm, int argc, Value *args);
int host_ws_recv(struct VM *vm, int argc, Value *args);
int host_ws_send(struct VM *vm, int argc, Value *args);

#endif /* BCVM_HOST_INTERNAL_H */
