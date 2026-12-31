/* Direct AArch64 basic-block JIT for the generic PPU decoder.
 *
 * Each compiled block executes a straight-line run of PPU instructions and
 * stops on a control-flow instruction, syscall, or unsupported opcode:
 *   return status 0 + st->cia = next guest PC (continue)
 *   return status 1 + st->cia = pc of the `sc` (dispatcher runs lv2_syscall)
 *   return status 2 + st->cia = pc of the unsupported instruction
 * The dispatcher (ppu_runtime.cpp) loops on blocks and uses the interpreter
 * for individual unsupported instructions. */
#ifndef DCP3_PPU_JIT_H
#define DCP3_PPU_JIT_H

#include "ppu_interp.h"

#include <stdint.h>
#include <stddef.h>

enum PpuJitStatus {
    PPU_JIT_CONTINUE = 0,
    PPU_JIT_SYSCALL = 1,
    PPU_JIT_UNSUPPORTED = 2,
};

#define PPU_JIT_FAST_SLOTS (1u << 16)

static inline uint32_t ppu_jit_chain_slot(uint32_t pc)
{
    return (((pc >> 2) * 2654435761u) >> 16);
}

/* Immutable chaining entry published in g_ppu_jit_chain; JIT exits load it
 * with a single release-published pointer and tail-jump straight into the
 * target block body (skipping that block's prologue/frame). */
struct PpuJitChainEntry {
    uint64_t chain_fn;   /* offset 0 */
    uint32_t pc;         /* offset 8 */
    uint32_t reserved;   /* offset 12 */
};

struct PpuJitBlock {
    uint32_t (*fn)(PpuState*) = nullptr;
    uint32_t (*chain_fn)(PpuState*) = nullptr;
    uint32_t start_pc = 0;
    uint32_t insn_count = 0;
    uint32_t code_size = 0;
};

typedef bool (*PpuJitFetchFn)(void* user, uint32_t pc, uint32_t* out);

#ifdef __cplusplus
extern "C" {
#endif

extern const PpuJitChainEntry* g_ppu_jit_chain[PPU_JIT_FAST_SLOTS];

bool dcps3_ppu_jit_supported(void);
bool dcps3_ppu_jit_enabled(void);
bool dcps3_ppu_jit_compile_block(uint32_t start_pc, PpuJitFetchFn fetch,
                                 void* user, PpuJitBlock* out,
                                 char* err, size_t err_size);

/* Generates and (on AArch64) executes a small PPU arithmetic/return block.
 * On non-AArch64 hosts it verifies translation only and reports SKIP. */
bool dcps3_ppu_jit_selftest(char* err, size_t err_size);

#ifdef __cplusplus
}
#endif

#endif
