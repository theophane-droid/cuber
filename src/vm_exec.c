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
    vm->cfg_head = NULL;
    vm->ckpt_head = NULL;
    vm->ckpt_next_id = 1;
    return vm;
}

void vm_destroy(VM* vm){
    if (!vm) return;
    for (int i=0;i<vm->sp;i++) value_free(&vm->stack[i]);
    for (int i=0;i<BCVM_MAX_GLOBALS;i++) value_free(&vm->globals[i]);
    cfg_clear(vm);
    vm_ckpt_clear(vm);
    free(vm);
}

int vm_execute(VM* vm, int max_steps){
    if (!vm) return -1;
    if (max_steps <= 0) max_steps = (vm->policy ? vm->policy->max_steps : 100000000);
    int steps = 0;
    for (;;){
        int rc = vm_step_once(vm);
        if (rc < 0) { return -1; }
        if (rc > 0) break;
        if (++steps > max_steps){ set_error(vm, BCERR_STEP_LIMIT); return -1; }
    }
    return 0;
}
