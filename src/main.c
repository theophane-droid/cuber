#include "bcvm.h"
#include "bytecode.h"
#include "policy.h"
#include "host.h"
#include "bootstrap_bc.h"
#include "embed_payload_bc.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static void usage(const char* prog){
    fprintf(stderr, "Usage: %s [options] bytecode.bc\n", prog);
    fprintf(stderr, "       %s --program payload.bc [options]\n", prog);
    fprintf(stderr, "       %s (no args) runs embedded payload (if built with -DBCVM_EMBED_PAYLOAD=ON)\n", prog);
    fprintf(stderr, "Options:\n");
    fprintf(stderr, "  -n                  allow network (accepted for compat; network is ON by default)\n");
    fprintf(stderr, "  -p                  allow process exec (accepted for compat; process is ON by default)\n");
    fprintf(stderr, "  -s STEPS            step budget for the WHOLE run (0 = unlimited, the default; see BCVM_MAX_STEPS)\n");
    fprintf(stderr, "  --program FILE       run embedded bootstrap and import FILE as proc id 1 (argc 0)\n");
    fprintf(stderr, "  --replace PROCID ARGC FILE  import FILE as procedure PROCID with argc ARGC before running the main bytecode\n");
    fprintf(stderr, "All capabilities (network, process, FFI, filesystem) are ON by default.\n");
    fprintf(stderr, "Restrict per capability with BCVM_ALLOW_{NETWORK,PROCESS,FFI,FS}=0 (see docs/security_policy.md).\n");
}

typedef struct ReplaceSpec {
    uint16_t proc_id;
    uint8_t argc;
    const char* path;
} ReplaceSpec;

static int read_file(const char* path, unsigned char** out_buf, size_t* out_len){
    *out_buf = NULL; *out_len = 0;
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0){ fclose(f); return 0; }
    long sz = ftell(f);
    if (sz < 0){ fclose(f); return 0; }
    if (fseek(f, 0, SEEK_SET) != 0){ fclose(f); return 0; }
    unsigned char* buf = (unsigned char*)malloc((size_t)sz);
    if (!buf){ fclose(f); return 0; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (rd != (size_t)sz){ _bc_wipe_free(buf, rd); return 0; }
    *out_buf = buf; *out_len = rd;
    return 1;
}

int main(int argc, char** argv){
    const char* path = NULL;
    const char* program_path = NULL;
    ReplaceSpec replaces[16];
    int nrepl = 0;

    Policy* pol = policy_from_env();

    int i = 1;
    for (; i < argc; i++){
        if (strcmp(argv[i], "--program") == 0 && i + 1 < argc){
            program_path = argv[++i];
            continue;
        }
        if (strcmp(argv[i], "--replace") == 0 && i + 3 < argc){
            if (nrepl >= (int)(sizeof(replaces)/sizeof(replaces[0]))){
                fprintf(stderr, "Too many --replace entries\n");
                return 1;
            }
            int proc_id = atoi(argv[++i]);
            int pargc = atoi(argv[++i]);
            const char* f = argv[++i];
            if (proc_id < 0 || proc_id > 0xFFFF || pargc < 0 || pargc > 0xFF){
                fprintf(stderr, "Bad --replace PROCID/ARGC\n");
                return 1;
            }
            replaces[nrepl].proc_id = (uint16_t)proc_id;
            replaces[nrepl].argc = (uint8_t)pargc;
            replaces[nrepl].path = f;
            nrepl++;
            continue;
        }

        if (argv[i][0] == '-'){
            if (strcmp(argv[i], "-n") == 0) pol->allow_network = true;
            else if (strcmp(argv[i], "-p") == 0) pol->allow_process = true;
            else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc){ pol->max_steps = atoi(argv[++i]); }
            else { usage(argv[0]); return 1; }
        } else {
            path = argv[i];
            break;
        }
    }
    /* Remaining command-line entries after the bytecode path become the
       runtime argv exposed to bytecode via ARGC/ARGV/ARGV_INT. */
    const char** rt_args = NULL;
    int rt_n = 0;
    if (path && i + 1 < argc){
        rt_args = (const char**)&argv[i+1];
        rt_n = argc - (i + 1);
    }

    /* If --program is used, we run the embedded bootstrap and import the payload as proc id 1. */
    Bytecode bc;
    memset(&bc, 0, sizeof(bc));
    unsigned char* payload_buf = NULL;
    size_t payload_len = 0;
    int payload_owned = 0;

    if (program_path){
        if (!read_file(program_path, &payload_buf, &payload_len)){
            fprintf(stderr, "Failed to read payload bytecode: %s\n", program_path);
            policy_destroy(pol);
            return 1;
        }
        payload_owned = 1;
        if (!bc_load_mem(BCVM_BOOTSTRAP_BC, BCVM_BOOTSTRAP_BC_LEN, &bc)){
            fprintf(stderr, "Failed to load embedded bootstrap bytecode\n");
            if (payload_owned) _bc_wipe_free(payload_buf, payload_len);
            policy_destroy(pol);
            return 1;
        }
    } else {
        /* No --program: either run a provided bytecode file, or (if built with an embedded payload)
         * run the embedded bootstrap + embedded payload as proc 1.
         */
        if (!path){
            if (BCVM_EMBED_PAYLOAD_BC_LEN > 0){
                if (!bc_load_mem(BCVM_BOOTSTRAP_BC, BCVM_BOOTSTRAP_BC_LEN, &bc)){
                    fprintf(stderr, "Failed to load embedded bootstrap bytecode\n");
                    policy_destroy(pol);
                    return 1;
                }
                payload_buf = (unsigned char*)BCVM_EMBED_PAYLOAD_BC;
                payload_len = (size_t)BCVM_EMBED_PAYLOAD_BC_LEN;
                program_path = "<embedded>"; /* reuse program_path flow to import proc 1 */
            } else {
                usage(argv[0]);
                fprintf(stderr, "No bytecode file provided (and no embedded payload was built).\n");
                policy_destroy(pol);
                return 1;
            }
        } else {
            if (!bc_load_file(path, &bc)){
                fprintf(stderr, "Failed to load bytecode: %s\n", path);
                policy_destroy(pol);
                return 1;
            }
        }
    }

    Host* host = host_create();
    if (rt_n > 0) host_set_args(host, rt_n, rt_args);
    VM* vm = vm_create(&bc, host, pol);
    if (!vm){
        fprintf(stderr, "Failed to create VM\n");
        host_destroy(host);
        bc_free(&bc);
        if (payload_owned) _bc_wipe_free(payload_buf, payload_len);
        policy_destroy(pol);
        return 1;
    }

    /* Apply --replace entries */
    for (int r = 0; r < nrepl; r++){
        unsigned char* buf = NULL; size_t len = 0;
        if (!read_file(replaces[r].path, &buf, &len)){
            fprintf(stderr, "Failed to read replacement: %s\n", replaces[r].path);
            vm_destroy(vm);
            host_destroy(host);
            bc_free(&bc);
            if (payload_owned) _bc_wipe_free(payload_buf, payload_len);
            policy_destroy(pol);
            return 1;
        }
        if (vm_proc_import(vm, replaces[r].proc_id, replaces[r].argc, buf, len) != 0){
            fprintf(stderr, "vm_proc_import failed (proc id=%u)\n", (unsigned)replaces[r].proc_id);
            _bc_wipe_free(buf, len);
            vm_destroy(vm);
            host_destroy(host);
            bc_free(&bc);
            if (payload_owned) _bc_wipe_free(payload_buf, payload_len);
            policy_destroy(pol);
            return 1;
        }
        _bc_wipe_free(buf, len);
    }

    /* If --program or embedded payload: import payload as proc 1 argc 0 */
    if (program_path){
        if (vm_proc_import(vm, 1, 0, payload_buf, payload_len) != 0){
            fprintf(stderr, "Failed to import payload as proc 1\n");
            vm_destroy(vm);
            host_destroy(host);
            bc_free(&bc);
            /* payload_buf may point to embedded data; only free if it came from a file */
            if (payload_buf && program_path && strcmp(program_path, "<embedded>") != 0) _bc_wipe_free(payload_buf, payload_len);
            policy_destroy(pol);
            return 1;
        }
    }

    int rc = vm_execute(vm, pol->max_steps);
    int last_error = bcvm_get_last_error(vm);
    if (rc != 0){
        fprintf(stderr, "cuber: runtime error %d (%s)\n", last_error, bcvm_errstr(last_error));
    }

    vm_destroy(vm);
    host_destroy(host);
    bc_free(&bc);
    if (payload_buf && program_path && strcmp(program_path, "<embedded>") != 0) _bc_wipe_free(payload_buf, payload_len);
    policy_destroy(pol);

    return rc == 0 ? 0 : 1;
}
