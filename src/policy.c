
#include "policy.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* Portable case-insensitive comparison (avoid <strings.h> on Windows). */
static int icmp(const char* a, const char* b) {
    if (!a || !b) return (a==b)?0:1;
    while (*a && *b) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static bool env_on(const char* v){
    if (!v) return false;
    return strcmp(v, "1")==0 || icmp(v, "true")==0 || icmp(v, "yes")==0;
}

Policy* policy_default(void){
    Policy* p = (Policy*)calloc(1, sizeof(Policy));
    if (!p) return NULL;
    p->allow_network = false;
    p->allow_process = false;
    p->allow_ffi = false;
    p->allow_insecure_tls = false;
    p->restrict_loopback_only = true;
    p->max_steps = 100000;
    p->allow_fs = false;
    p->fs_root = NULL;
    p->max_stack = 1024;
    return p;
}

Policy* policy_from_env(void){
    Policy* p = policy_default();
    if (!p) return NULL;
    const char* net = getenv("BCVM_ALLOW_NETWORK");
    const char* proc= getenv("BCVM_ALLOW_PROCESS");
    const char* ffi = getenv("BCVM_ALLOW_FFI");
    const char* tls = getenv("BCVM_INSECURE_TLS");
    const char* loop= getenv("BCVM_LOOPBACK_ONLY");
    const char* steps = getenv("BCVM_MAX_STEPS");
const char* fs = getenv("BCVM_ALLOW_FS");
const char* fsroot = getenv("BCVM_FS_ROOT");
    const char* stack = getenv("BCVM_MAX_STACK");
    /* Security defaults: deny-by-default, opt-in via env vars. */
    if (env_on(net))  p->allow_network = true;
    if (env_on(proc)) p->allow_process = true;
    if (env_on(fs))   p->allow_fs = true;
    if (env_on(ffi))  p->allow_ffi = true;
    if (env_on(tls))  p->allow_insecure_tls = true;

    /* Loopback-only default: true. Set BCVM_LOOPBACK_ONLY=0/false/no to disable. */
    if (loop && !env_on(loop)) p->restrict_loopback_only = false;

    if (steps) p->max_steps = atoi(steps);
    if (fsroot){ p->fs_root = strdup(fsroot); }
    if (stack) p->max_stack = atoi(stack);
    return p;
}

void policy_destroy(Policy* p){ if (!p) return; if (p->fs_root) free(p->fs_root); free(p);}
