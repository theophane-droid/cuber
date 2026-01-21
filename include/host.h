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
void  host_destroy(Host* h);

int host_call(Host* h, struct VM* vm, uint16_t id, uint8_t argc);

#endif
