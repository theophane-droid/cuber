#include "bcvm.h"
#include "bytecode.h"
#include "policy.h"
#include "host.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static void usage(const char* prog){
    fprintf(stderr, "Usage: %s [-n] [-p] [-s STEPS] bytecode.bc\n", prog);
    fprintf(stderr, "  -n  allow network (or set env BCVM_ALLOW_NETWORK=1)\n");
    fprintf(stderr, "  -p  allow process exec (or set env BCVM_ALLOW_PROCESS=1)\n");
    fprintf(stderr, "  -s  max steps (override policy)\n");
}

int main(int argc, char** argv){
    const char* path = NULL;
    Policy* pol = policy_from_env();
    int i=1;
    for (; i<argc; i++){
        if (argv[i][0]=='-'){
            if (strcmp(argv[i], "-n")==0) pol->allow_network = true;
            else if (strcmp(argv[i], "-p")==0) pol->allow_process = true;
            else if (strcmp(argv[i], "-s")==0 && i+1<argc){ pol->max_steps = atoi(argv[++i]); }
            else { usage(argv[0]); return 1; }
        } else { path = argv[i]; break; }
    }
    if (!path){
        usage(argv[0]);
        fprintf(stderr, "No bytecode file provided.\n");
        return 1;
    }
    Bytecode bc;
    if (!bc_load_file(path, &bc)){
        fprintf(stderr, "Failed to load bytecode: %s\n", path);
        return 1;
    }
    Host* host = host_create();
    VM* vm = vm_create(&bc, host, pol);
    pol->max_steps = 10000000 ; //override config
    int rc = vm_execute(vm, pol->max_steps);
    int last_error = bcvm_get_last_error(vm);
    vm_destroy(vm);
    host_destroy(host);
    bc_free(&bc);
    policy_destroy(pol);
    printf("%d", last_error); 
    return rc==0 ? 0 : 1;
}
