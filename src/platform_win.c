
#ifdef _WIN32
#include "platform.h"
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

int platform_init(){
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2,2), &wsa) != 0) return -1;
    return 0;
}
void platform_shutdown(){
    WSACleanup();
}

int platform_exec(const char* path, const char* const* argv, struct ProcResult* out){
    // Build command line
    char cmd[4096] = {0};
    size_t pos = 0;
    for (int i=0; argv[i]; ++i){
        size_t len = strlen(argv[i]);
        if (pos + len + 3 >= sizeof(cmd)) break;
        cmd[pos++] = '"';
        memcpy(&cmd[pos], argv[i], len);
        pos += len;
        cmd[pos++] = '"';
        cmd[pos++] = ' ';
    }
    cmd[pos] = '\0';

    STARTUPINFOA si = {0};
    PROCESS_INFORMATION pi = {0};
    si.cb = sizeof(si);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)){
        return -1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    if (out) out->exit_code = (int)exit_code;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}

int net_connect(const char* host, const char* port, sock_t* out_sock){
    struct addrinfo hints, *res=NULL, *rp=NULL;
    ZeroMemory(&hints, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int err = getaddrinfo(host, port, &hints, &res);
    if (err != 0) return -1;
    SOCKET s = INVALID_SOCKET;
    for (rp=res; rp; rp=rp->ai_next){
        s = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        if (connect(s, rp->ai_addr, (int)rp->ai_addrlen) == 0) break;
        closesocket(s); s = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (s == INVALID_SOCKET) return -1;
    *out_sock = s;
    return 0;
}
int net_send(sock_t s, const void* buf, size_t len, int* sent){
    int n = send(s, (const char*)buf, (int)len, 0);
    if (n == SOCKET_ERROR) return -1;
    if (sent) *sent = n;
    return 0;
}
int net_recv(sock_t s, void* buf, size_t len, int* recvd){
    int n = recv(s, (char*)buf, (int)len, 0);
    if (n == SOCKET_ERROR) return -1;
    if (recvd) *recvd = n;
    return 0;
}
int net_close(sock_t s){ return closesocket(s); }

int net_listen(const char* host, const char* port, int backlog, sock_t* out_listener){
    struct addrinfo hints, *res=NULL, *rp=NULL;
    ZeroMemory(&hints, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    int err = getaddrinfo(host, port, &hints, &res);
    if (err != 0) return -1;
    SOCKET s = INVALID_SOCKET;
    for (rp=res; rp; rp=rp->ai_next){
        s = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        BOOL opt = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
        if (bind(s, rp->ai_addr, (int)rp->ai_addrlen)==0) break;
        closesocket(s); s = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (s == INVALID_SOCKET) return -1;
    if (listen(s, backlog) != 0){ closesocket(s); return -1; }
    *out_listener = s;
    return 0;
}
int net_accept(sock_t listener, sock_t* out_client){
    SOCKET c = accept(listener, NULL, NULL);
    if (c == INVALID_SOCKET) return -1;
    *out_client = c;
    return 0;
}
int64_t platform_time_ms(void){
    return (int64_t)GetTickCount64();
}
void platform_sleep_ms(int ms){
    if (ms > 0) Sleep((DWORD)ms);
}

#endif

int platform_realpath(const char* in, char* out, size_t outsz){
    if (!in || !out || outsz==0) return -1;
    DWORD n = GetFullPathNameA(in, (DWORD)outsz, out, NULL);
    if (n==0 || n >= outsz) return -1;
    return 0;
}
