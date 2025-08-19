
#ifndef _WIN32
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
    *out_listener = sfd;
    return 0;
}
int net_accept(sock_t listener, sock_t* out_client){
    int c = accept(listener, NULL, NULL);
    if (c < 0) return -1;
    *out_client = c;
    return 0;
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
