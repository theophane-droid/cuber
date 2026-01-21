
#ifndef POLICY_H
#define POLICY_H

#include <stdbool.h>

typedef struct Policy {
    bool allow_fs;
    char* fs_root;
    bool allow_network;
    bool allow_process;
    bool allow_ffi; /* allow dynamic FFI imports/calls */
    bool allow_insecure_tls; /* if true, skip TLS cert verification for HTTPS */
    bool restrict_loopback_only; /* network restricted to 127.0.0.1 / ::1 when true */
    int  max_steps;
    int  max_stack;
} Policy;

struct Policy* policy_default(void);
struct Policy* policy_from_env(void);
void policy_destroy(struct Policy* p);

#endif
