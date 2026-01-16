#ifndef BCVM_DEBUG_H
#define BCVM_DEBUG_H
#include <stdio.h>
#ifndef BCVM_DEBUG
#define BCVM_DEBUG 0
#endif
#if BCVM_DEBUG
#define BCVM_DBG(...) do { fprintf(stderr, "[bcvm] "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } while(0)
#else
#define BCVM_DBG(...) do { (void)0; } while(0)
#endif
#endif
