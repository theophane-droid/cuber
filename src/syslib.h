#pragma once
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static inline void* syslib_open(const char* p){ return (void*)LoadLibraryA(p); }
static inline void* syslib_sym(void* h, const char* s){ return (void*)GetProcAddress((HMODULE)h, s); }
static inline int   syslib_close(void* h){ return FreeLibrary((HMODULE)h)?0:-1; }
#else
#include <dlfcn.h>
static inline void* syslib_open(const char* p){ return dlopen(p, RTLD_LAZY); }
static inline void* syslib_sym(void* h, const char* s){ return dlsym(h, s); }
static inline int   syslib_close(void* h){ return dlclose(h); }
#endif
