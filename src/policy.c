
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

/* A policy variable can be both an opt-in AND an opt-out:
   unset          -> keep the lab default (enabled)
   "1"/"true"/"yes" -> enabled
   "0"/"false"/"no"  -> disabled
*/
static bool env_truthy(const char* v){
    if (!v) return false;
    return strcmp(v, "1")==0 || icmp(v, "true")==0 || icmp(v, "yes")==0;
}
static bool env_falsey(const char* v){
    if (!v) return false;
    return strcmp(v, "0")==0 || icmp(v, "false")==0 || icmp(v, "no")==0;
}

Policy* policy_default(void){
    Policy* p = (Policy*)calloc(1, sizeof(Policy));
    if (!p) return NULL;
    /* Lab posture: everything is ON by default. This engine is a purple-team
       exercise tool and is run deliberately by an operator; an agent that
       has to be reconfigured for minutes ("why is networking off again?")
       defeats its purpose. Restrict via the BCVM_* env variables or -s
       (0/negative = off). */
    p->allow_network = true;
    p->allow_process = true;
    p->allow_ffi = true;
    p->allow_fs = true;
    p->allow_insecure_tls = true;
    p->restrict_loopback_only = false;
    /* Step budget for the whole vm_execute run: 0 = unlimited. Long-running
       agents (beacons, supervisors) execute for hours; opt back in with -s
       N, BCVM_MAX_STEPS=N or config.set("POLY", "STEP", N) for sandboxes. */
    p->max_steps = 0;
    p->fs_root = NULL;
    p->max_stack = 1024;
    return p;
}

static void env_toggle(const char* v, bool* target){
    if (!v) return;                 /* unset -> keep the default */
    if (env_truthy(v)) *target = true;
    if (env_falsey(v)) *target = false;
}

Policy* policy_from_env(void){
    Policy* p = policy_default();
    if (!p) return NULL;
    env_toggle(getenv("BCVM_ALLOW_NETWORK"), &p->allow_network);
    env_toggle(getenv("BCVM_ALLOW_PROCESS"), &p->allow_process);
    env_toggle(getenv("BCVM_ALLOW_FFI"),      &p->allow_ffi);
    env_toggle(getenv("BCVM_ALLOW_FS"),       &p->allow_fs);
    env_toggle(getenv("BCVM_INSECURE_TLS"),   &p->allow_insecure_tls);
    /* Loopback-only: default off (operators beacon to remote C2s).
       BCVM_LOOPBACK_ONLY=1 locks the engine to 127.0.0.1/::1/localhost. */
    {
        const char* loop = getenv("BCVM_LOOPBACK_ONLY");
        if (loop){
            if (env_truthy(loop)) p->restrict_loopback_only = true;
            if (env_falsey(loop)) p->restrict_loopback_only = false;
        }
    }
    {
        const char* steps = getenv("BCVM_MAX_STEPS");
        if (steps) p->max_steps = atoll(steps);   /* 0 = unlimited */
    }
    {
        const char* fsroot = getenv("BCVM_FS_ROOT");
        if (fsroot){ free(p->fs_root); p->fs_root = strdup(fsroot); }
    }
    {
        const char* stack = getenv("BCVM_MAX_STACK");
        if (stack) p->max_stack = atoll(stack);
    }
    return p;
}

void policy_destroy(Policy* p){ if (!p) return; if (p->fs_root) free(p->fs_root); free(p);}
