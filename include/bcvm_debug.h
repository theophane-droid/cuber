#ifndef BCVM_DEBUG_RT_H
#define BCVM_DEBUG_RT_H

#include <stdint.h>
#include <stddef.h>

#ifdef _WIN32
  #ifdef BCVM_SHARED_BUILD
    #define BCDBG_API __declspec(dllexport)
  #else
    #define BCDBG_API __declspec(dllimport)
  #endif
#else
  #define BCDBG_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BcDbgRt BcDbgRt;

typedef enum {
  BCDBG_NIL = 0,
  BCDBG_BOOL = 1,
  BCDBG_INT = 2,
  BCDBG_FLOAT = 3,
  BCDBG_STRING = 4,
  BCDBG_BYTES = 5,
} BcDbgValType;

typedef struct {
  int type;        /* BcDbgValType */
  int b;           /* for bool */
  int64_t i;       /* for int */
  double f;        /* for float */
  char* s;         /* malloc'd (UTF-8), for string */
  uint8_t* by;     /* malloc'd, for bytes */
  size_t len;      /* string/bytes length */
} BcDbgVal;

/* Create a runtime from a .bc file.
 * Uses host_create() and policy_from_env().
 */
BCDBG_API BcDbgRt* bcdbg_create_from_file(const char* path);
BCDBG_API void     bcdbg_destroy(BcDbgRt* rt);

/* Execute one instruction.
 * Returns: 0 (continue), 1 (HALT), -1 (fatal error)
 */
BCDBG_API int      bcdbg_step(BcDbgRt* rt);

/* Run until HALT or error (or step limit if max_steps > 0).
 * Mirrors vm_execute().
 */
BCDBG_API int      bcdbg_run(BcDbgRt* rt, int max_steps);

/* VM state helpers */
BCDBG_API size_t   bcdbg_ip_off(BcDbgRt* rt);
BCDBG_API int      bcdbg_next_opcode(BcDbgRt* rt);
BCDBG_API int      bcdbg_last_error(BcDbgRt* rt);
BCDBG_API int      bcdbg_stack_size(BcDbgRt* rt);
BCDBG_API int      bcdbg_stack_peek(BcDbgRt* rt, int idx_from_top, BcDbgVal* out);

/* Call a hostcall (by id) without disturbing the VM stack.
 * - args: array of argc values
 * - out_rets: caller-allocated array of max_rets values
 * - out_nrets: set to the number of returned values (0..max_rets)
 * Returns 0 on success, -1 on error.
 */
BCDBG_API int      bcdbg_hostcall(
  BcDbgRt* rt,
  uint16_t host_id,
  int argc,
  const BcDbgVal* args,
  int* out_nrets,
  BcDbgVal* out_rets,
  int max_rets
);

/* Free heap fields inside a BcDbgVal (s/by). Safe to call on any value. */
BCDBG_API void     bcdbg_val_free(BcDbgVal* v);

#ifdef __cplusplus
}
#endif

#endif
