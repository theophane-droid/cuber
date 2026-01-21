#pragma once
/*
 * Optional embedded payload bytecode (module-style) stored in a dedicated
 * binary section. When BCVM_EMBED_PAYLOAD is enabled at build time, this
 * contains the raw .bc file bytes. Otherwise, the length is 0.
 */

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

extern const unsigned char BCVM_EMBED_PAYLOAD_BC[];
extern const size_t BCVM_EMBED_PAYLOAD_BC_LEN;

#ifdef __cplusplus
}
#endif
