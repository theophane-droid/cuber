#pragma once
#include <stdint.h>
#include "bcvm.h"   /* pour VM, Value, VAL_* */

/* IDs hostcall (ajoutez-les à votre enum/dispatch) */
enum {
  HOST_FFI_LIB_OPEN = 60,    /* (libpath:string) -> int handle */
  HOST_FFI_LIB_SYM  = 61,    /* (handle:int, symbol:string) -> int funcptr */
  HOST_FFI_LIB_CLOSE= 62,    /* (handle:int) -> int rc */

  HOST_FFI_SIG_BEGIN= 63,    /* (abi:int) -> void (0:DEFAULT,1:SYSV,2:WIN64) */
  HOST_FFI_SIG_PARAM= 64,    /* (type_id:int) -> void */
  HOST_FFI_SIG_RET  = 65,    /* (type_id:int) -> void */
  HOST_FFI_SIG_CLEAR= 66,    /* () -> void */

  HOST_FFI_MAKE_CSTR= 67,    /* (s:string) -> ptr(int64) */
  HOST_FFI_MAKE_WSTR= 68,    /* (s:string) -> ptr(int64, UTF-16LE) */

  HOST_FFI_STRUCT_NEW   = 69, /* (type_id:int) -> ptr(int64) */
  HOST_FFI_STRUCT_GET   = 70, /* (ptr:int64, type_id:int, offset:int) -> value */
  HOST_FFI_STRUCT_SET   = 71, /* (ptr:int64, type_id:int, offset:int, value) -> int rc */

  HOST_FFI_CALL     = 72,    /* (funcptr:int64, nargs:int, [nargs values...]) -> ret */

  HOST_FFI_TDEF_PRIMITIVE     = 73, /* (kind:int) -> type_id (voir FFI_KIND_*) */
  HOST_FFI_TDEF_STRUCT_BEGIN  = 74, /* () -> void (ouvre un builder) */
  HOST_FFI_TDEF_STRUCT_FIELD  = 75, /* (type_id:int, pad:int) -> void (pad>=0 ajoute octets vides) */
  HOST_FFI_TDEF_STRUCT_END    = 76, /* () -> type_id */

  HOST_FFI_MEM_READ  = 77,   /* (addr:int64, size:int) -> bytes:string */
  HOST_FFI_MEM_WRITE = 78,   /* (addr:int64, data:string) -> int written */

  HOST_PTR_ALLOC = 90,       /* (size:int) -> ptr(int64) */
  HOST_PTR_FREE  = 91,       /* (ptr:int64) -> int rc */
  HOST_PTR_PEEK8 = 92,       /* (ptr:int64) -> int */
  HOST_PTR_PEEK16= 93,       /* (ptr:int64) -> int */
  HOST_PTR_PEEK32= 94,       /* (ptr:int64) -> int */
  HOST_PTR_PEEK64= 95,       /* (ptr:int64) -> int64 */
  HOST_PTR_POKE8 = 96,       /* (ptr:int64, val:int) -> int rc */
  HOST_PTR_POKE16= 97,       /* (ptr:int64, val:int) -> int rc */
  HOST_PTR_POKE32= 98,       /* (ptr:int64, val:int) -> int rc */
  HOST_PTR_POKE64= 99        /* (ptr:int64, val:int64) -> int rc */
};

/* Kinds primitifs pour TDEF_PRIMITIVE */
// enum {
//   FFI_KIND_I8=1, FFI_KIND_U8, FFI_KIND_I16, FFI_KIND_U16,
//   FFI_KIND_I32, FFI_KIND_U32, FFI_KIND_I64, FFI_KIND_U64,
//   FFI_KIND_F32, FFI_KIND_F64, FFI_KIND_PTR, FFI_KIND_CSTR, FFI_KIND_WSTR
// };

/* ABI codes pour SIG_BEGIN */
enum { FFI_ABI_DEFAULT=0, FFI_ABI_SYSV=1, FFI_ABI_WIN64=2 };

/* Handler FFI à appeler depuis votre switch host_call() */
int host_ffi_handle(struct VM* vm, uint16_t id, int argc, struct Value* args);
