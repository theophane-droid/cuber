#ifndef HOST_H
#define HOST_H

#include "bcvm.h"
#include "bcvm_ref.h"
#include <stdint.h>

/* Host call IDs — generated from bcvm_ref.h (single source of truth) */
enum {
#define X(sym, value) sym = (value),
    BCVM_HOSTCALL_LIST(X)
#undef X
};

typedef struct Host Host;

Host* host_create(void);
/* Set runtime argv exposed to bytecode through ARGC/ARGV/ARGV_INT.
   argc is limited to 64; strings are copied. */
void host_set_args(Host* host, int argc, const char* const* argv);
void  host_destroy(Host* h);

int host_call(Host* h, struct VM* vm, uint16_t id, uint8_t argc);

/* Internal (vm_core.c frame-return path): drop the reentrancy depth of a
   dispatch hook once its frame returned. */
void host_hook_depth_leave(Host* h, int slot);

#endif
