
#include "policy.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool env_on(const char* v){
    if (!v) return false;
    return strcmp(v, "1")==0 || strcasecmp(v, "true")==0 || strcasecmp(v, "yes")==0;
}

Policy* policy_default(void){
    Policy* p = (Policy*)calloc(1, sizeof(Policy));
    if (!p) return NULL;
    p->allow_network = false;
    p->allow_process = false;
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
    const char* tls = getenv("BCVM_INSECURE_TLS");
    const char* loop= getenv("BCVM_LOOPBACK_ONLY");
    const char* steps = getenv("BCVM_MAX_STEPS");
const char* fs = getenv("BCVM_ALLOW_FS");
const char* fsroot = getenv("BCVM_FS_ROOT");
    const char* stack = getenv("BCVM_MAX_STACK");
#ifdef _WIN32
#define strcasecmp _stricmp
#endif
    // if (env_on(net)) p->allow_network = true;
    // if (env_on(proc)) p->allow_process = true;
    // if (loop && !env_on(loop)) p->restrict_loopback_only = false;

    // allow every policy
    p->allow_network = true;
    p->allow_process = true;
    p->restrict_loopback_only = false;
    p->allow_fs = true;
    if (env_on(tls)) p->allow_insecure_tls = true;

    if (steps) p->max_steps = atoi(steps);
    // if (env_on(fs)) p->allow_fs = true;
    if (fsroot){ p->fs_root = strdup(fsroot); }
    if (stack) p->max_stack = atoi(stack);
    return p;
}

void policy_destroy(Policy* p){ if (!p) return; if (p->fs_root) free(p->fs_root); free(p);}
