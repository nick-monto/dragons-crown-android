/* Executable code memory for the AArch64 PPU JIT.
 *
 * Uses a memfd dual mapping (RW view for writing, RX view for execution) so
 * W^X stays intact while functions are emitted. The Android device spike
 * verified memfd_create + dual mmap works on the AYN Thor. */
#ifndef DCP3_JIT_CODE_MEM_H
#define DCP3_JIT_CODE_MEM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Reserve `bytes` of code space. On success returns 1 and sets the writable
 * and executable views of the same bytes. The executable view is not published
 * to callers until dcps3_jit_code_commit() flushes the instruction cache. */
int dcps3_jit_code_claim(size_t bytes, void** rw, void** rx);

/* Flush instruction cache for [rx, rx+bytes). Call after writing the block. */
void dcps3_jit_code_commit(void* rx, size_t bytes);

/* True when memfd dual mappings are available on this build/platform. */
int dcps3_jit_code_available(void);

#ifdef __cplusplus
}
#endif

#endif
