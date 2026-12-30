/* Runtime AArch64 SPU block JIT (Plan 2).
 *
 * SPURS job binaries are decoded from the guest image and translated into
 * native AArch64 basic blocks on demand. Complex SPU operations call the same
 * spu_* helpers as the interpreter; control flow and block dispatch stay in
 * native code. Unsupported instructions fall back to the interpreter one
 * instruction at a time. No game data or translated code is stored in the APK. */
#ifndef DCP3_SPU_JIT_H
#define DCP3_SPU_JIT_H

#include "spu_context.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int dcps3_spu_jit_supported(void);
int dcps3_spu_jit_enabled(void);
void dcps3_spu_jit_install(void);

#ifdef __cplusplus
}
#endif

#endif /* DCP3_SPU_JIT_H */
