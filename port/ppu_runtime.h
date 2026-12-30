/* Runtime wiring for the runtime PPU decoder/JIT/fallback interpreter.
 *
 * Every OPD function start maps to the runtime shim, which executes compiled
 * AArch64 blocks and falls back to the interpreter for unsupported
 * instructions. HLE imports are dispatched by stub address and lv2 syscalls
 * by the `sc` instruction. */
#ifndef DCP3_PPU_RUNTIME_H
#define DCP3_PPU_RUNTIME_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* True when DCP3_PPU_INTERP is enabled in the environment. */
int  dcps3_ppu_interp_enabled(void);

/* Parse the EBOOT, register every OPD function start to the runtime shim,
 * and remember the import stub -> NID map and the entry code. Call after
 * ppu_load_elf(). Returns 1 on success. */
int  dcps3_ppu_interp_install(const char* eboot_path, uint32_t entry_opd);

/* The ppu_fn installed for every guest function. */
void dcps3_ppu_interp_shim(void* ctx);

#ifdef __cplusplus
}
#endif

#endif
