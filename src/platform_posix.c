
#ifndef _WIN32
#define _XOPEN_SOURCE 700
#include "platform.h"
#include <spawn.h>
#include <sys/wait.h>
#include <errno.h>
#include <time.h>
#include <sys/time.h>
#include <strings.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <signal.h>
#include <setjmp.h>
#include <fcntl.h>
#include <poll.h>

extern char **environ;

int platform_init(){ return 0; }
void platform_shutdown(){}

int platform_exec(const char* path, const char* const* argv, struct ProcResult* out){
    pid_t pid;
    int rc = posix_spawnp(&pid, path, NULL, NULL, (char* const*)argv, environ);
    if (rc != 0) return -1;
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    if (WIFEXITED(status)) {
        if (out) out->exit_code = WEXITSTATUS(status);
        return 0;
    }
    return -1;
}

int net_connect(const char* host, const char* port, sock_t* out_sock){
    struct addrinfo hints, *res = NULL, *rp = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int err = getaddrinfo(host, port, &hints, &res);
    if (err != 0) return -1;
    int sfd = -1;
    for (rp = res; rp != NULL; rp = rp->ai_next) {
        sfd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (sfd == -1) continue;
        if (connect(sfd, rp->ai_addr, rp->ai_addrlen) == 0) break;
        close(sfd); sfd = -1;
    }
    freeaddrinfo(res);
    if (sfd == -1) return -1;
    *out_sock = sfd;
    return 0;
}
int net_send(sock_t s, const void* buf, size_t len, int* sent){
    ssize_t n = send(s, buf, len, 0);
    if (n < 0) return -1;
    if (sent) *sent = (int)n;
    return 0;
}
int net_recv(sock_t s, void* buf, size_t len, int* recvd){
    ssize_t n = recv(s, buf, len, 0);
    if (n < 0) return -1;
    if (recvd) *recvd = (int)n;
    return 0;
}
int net_close(sock_t s){ return close(s); }

int net_listen(const char* host, const char* port, int backlog, sock_t* out_listener){
    struct addrinfo hints, *res=NULL, *rp=NULL;
    memset(&hints,0,sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    int err = getaddrinfo(host, port, &hints, &res);
    if (err != 0) return -1;
    int sfd=-1;
    for (rp=res; rp; rp=rp->ai_next){
        sfd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (sfd == -1) continue;
        int opt = 1;
        setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        if (bind(sfd, rp->ai_addr, rp->ai_addrlen)==0) break;
        close(sfd); sfd=-1;
    }
    freeaddrinfo(res);
    if (sfd == -1) return -1;
    if (listen(sfd, backlog) != 0){ close(sfd); return -1; }
    /* non-blocking listener: accept() returns immediately (EWOULDBLOCK)
       when no client is pending; accepted sockets stay blocking */
    int fl = fcntl(sfd, F_GETFL, 0);
    fcntl(sfd, F_SETFL, fl | O_NONBLOCK);
    *out_listener = sfd;
    return 0;
}
int net_accept(sock_t listener, sock_t* out_client){
    int c = accept(listener, NULL, NULL);
    if (c < 0) return -1;
    *out_client = c;
    return 0;
}
int net_poll_readable(sock_t s, int timeout_ms){
    struct pollfd pfd;
    memset(&pfd, 0, sizeof(pfd));
    pfd.fd = s;
    pfd.events = POLLIN;
    int rc = poll(&pfd, 1, timeout_ms);
    if (rc <= 0) return 0;
    return (pfd.revents & (POLLIN | POLLHUP | POLLERR)) ? 1 : 0;
}

#endif


int64_t platform_time_ms(void){
#if defined(CLOCK_MONOTONIC)
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)==0){
        return (int64_t)ts.tv_sec*1000 + ts.tv_nsec/1000000;
    }
#endif
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec*1000 + tv.tv_usec/1000;
}
void platform_sleep_ms(int ms){
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec = ms/1000;
    ts.tv_nsec = (long)(ms%1000)*1000000L;
    nanosleep(&ts, NULL);
}


int platform_realpath(const char* in, char* out, size_t outsz){
    if (!in || !out || outsz==0) return -1;
    char* r = realpath(in, NULL);
    if (!r) return -1;
    size_t len = strlen(r);
    if (len+1 > outsz){ free(r); return -1; }
    memcpy(out, r, len+1);
    free(r);
    return 0;
}

/* ===== Guarded dynamic FFI call =====
 * Native calls resolved at runtime have no signature information, so a
 * mismatched argument can fault the whole process. This wrapper installs
 * temporary handlers for SIGSEGV/SIGBUS/SIGFPE/SIGILL around the call and
 * recovers with siglongjmp, so the VM survives a faulting native call.
 */
#ifndef _WIN32

static uint64_t ffi_call_u64(void* fn, const uint64_t* argv, int n){
  switch(n){
    case 0: return ((uint64_t(*)())fn)();
    case 1: return ((uint64_t(*)(uint64_t))fn)(argv[0]);
    case 2: return ((uint64_t(*)(uint64_t,uint64_t))fn)(argv[0],argv[1]);
    case 3: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2]);
    case 4: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3]);
    case 5: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4]);
    case 6: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5]);
    case 7: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6]);
    case 8: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7]);
    case 9: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8]);
    case 10: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9]);
    case 11: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9],argv[10]);
    case 12: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9],argv[10],argv[11]);
    case 13: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9],argv[10],argv[11],argv[12]);
    case 14: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9],argv[10],argv[11],argv[12],argv[13]);
    case 15: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9],argv[10],argv[11],argv[12],argv[13],argv[14]);
    case 16: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9],argv[10],argv[11],argv[12],argv[13],argv[14],argv[15]);
    default: return 0;
  }
}

static __thread sigjmp_buf g_ffi_jmp;
static __thread volatile sig_atomic_t g_ffi_active;

static void ffi_fault_sig(int sig){
    if (g_ffi_active) siglongjmp(g_ffi_jmp, 1);
    /* Not ours: restore default handling. */
    signal(sig, SIG_DFL);
    raise(sig);
}

int sys_ffi_call_guarded(void* fn, const uint64_t* argv, int n, uint64_t* out_ret){
    static const int sigs[4] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL };
    struct sigaction oldsa[4];
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = ffi_fault_sig;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_NODEFER;
    for (int i = 0; i < 4; i++){
        if (sigaction(sigs[i], &sa, &oldsa[i]) != 0) return -1;
    }
    int rc = 0;
    if (sigsetjmp(g_ffi_jmp, 1) == 0){
        g_ffi_active = 1;
        *out_ret = ffi_call_u64(fn, argv, n);
        g_ffi_active = 0;
    } else {
        g_ffi_active = 0;
        rc = -1; /* native call faulted */
    }
    for (int i = 0; i < 4; i++){
        sigaction(sigs[i], &oldsa[i], NULL);
    }
    return rc;
}

#endif /* !_WIN32 */
