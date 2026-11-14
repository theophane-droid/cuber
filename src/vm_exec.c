#include "vm_internal.h"

VM* vm_create(const Bytecode* bc, Host* host, Policy* policy){
    if (!bc || bc->magic != BCVM_MAGIC) return NULL;
    VM* vm = (VM*)calloc(1, sizeof(VM));
    if (!vm) return NULL;
    vm->bc = bc;
    vm->host = host;
    vm->policy = policy ? policy : policy_default();
    vm->sp = 0;
    memset(vm->globals, 0, sizeof(vm->globals));
    vm->ip = bc->code;
    vm->code_end = bc->code + bc->code_size;
    vm->last_error = 0;
    vm->fp = 0;
    memset(vm->procs, 0, sizeof(vm->procs));
    vm->print_hook_depth = 0;

    /* Register PROC 0 (main entrypoint) at offset 0 in the initial bytecode.
       This allows bytecode to CALLP 0 as a stable "main" reference.
    */
    vm->procs[0].used = 1;
    vm->procs[0].id = 0;
    vm->procs[0].argc = 0;
    vm->procs[0].addr = 0;
    vm->procs[0].bc = bc;
    vm->procs[0].owned_bc = NULL;
    vm->procs[0].name_str = 0xFFFF;
    bc_proc_name_idx(bc, 0, &vm->procs[0].name_str); /* in case the module names it */
    vm->cfg_head = NULL;
    vm->ckpt_head = NULL;
    vm->ckpt_next_id = 1;
    return vm;
}

void vm_destroy(VM* vm){
    if (!vm) return;
    for (int i=0;i<vm->sp;i++) value_free(&vm->stack[i]);
    for (int i=0;i<BCVM_MAX_GLOBALS;i++) value_free(&vm->globals[i]);
    /* Free modules owned by imported procedures (after values, so any
       remaining references into module pools were already released). */
    for (int i=0;i<BCVM_MAX_PROCS;i++){
        if (vm->procs[i].owned_bc){
            bc_free(vm->procs[i].owned_bc);
            free(vm->procs[i].owned_bc);
            vm->procs[i].owned_bc = NULL;
        }
    }
    cfg_clear(vm);
    vm_ckpt_clear(vm);
    free(vm);
}

int vm_execute(VM* vm, int max_steps){
    if (!vm) return -1;
    /* An explicit positive argument wins; otherwise the policy decides.
       max_steps <= 0 anywhere in the chain means UNLIMITED (long-running
       agents must never die of a step budget; opt in with -s N,
       BCVM_MAX_STEPS=N or config.set("POLY", "STEP", N)). */
    long long cap = max_steps;
    if (cap <= 0) cap = (vm->policy ? (long long)vm->policy->max_steps : 0);
    long long steps = 0;
    for (;;){
        int rc = vm_step_once(vm);
        if (rc < 0) { return -1; }
        if (rc > 0) break;
        if (cap > 0 && ++steps > cap){ set_error(vm, BCERR_STEP_LIMIT); return -1; }
    }
    return 0;
}
