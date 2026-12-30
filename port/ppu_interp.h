/* Generic PowerPC64 PPU interpreter core (first slice).
 *
 * Executes decoded PPU instructions against a caller-supplied guest memory
 * interface. No dependency on generated lifted code. Unsupported instructions
 * stop with PPU_STOP_UNSUPPORTED and include the decoded instruction. */
#ifndef DCP3_PPU_INTERP_H
#define DCP3_PPU_INTERP_H

#include "ppu_decode.h"

#include <stddef.h>
#include <stdint.h>

struct PpuState;

struct PpuMemory {
    void* user = nullptr;
    bool (*read)(void* user, uint32_t ea, void* out, size_t n) = nullptr;
    bool (*write)(void* user, uint32_t ea, const void* in, size_t n) = nullptr;
    /* Optional per-PC hook (import stubs / other non-instruction sites).
     * Return true when the hook handled the instruction stream at *pc and
     * updated *pc to the next guest PC. */
    bool (*special)(void* user, PpuState* state, uint32_t* pc) = nullptr;
    void* special_user = nullptr;
};

struct PpuState {
    uint64_t gpr[32] = {};
    double fpr[32] = {};
    alignas(16) uint8_t vr[32][16] = {};
    uint32_t cr = 0;
    uint64_t lr = 0;
    uint64_t ctr = 0;
    uint32_t xer = 0;
    uint32_t fpscr = 0;
    uint32_t vscr = 0;
    uint32_t vrsave = 0;
    uint64_t cia = 0;
    uint64_t reserve_addr = 0;
    uint64_t reserve_value = 0;
    uint32_t reserve_valid = 0;
    void* owner = nullptr;   /* ppu_context for toolkit reservation hooks */
};

enum PpuStopReason {
    PPU_STOP_RETURN = 0,
    PPU_STOP_SYSCALL,
    PPU_STOP_TRAP,
    PPU_STOP_UNSUPPORTED,
    PPU_STOP_FAULT,
    PPU_STOP_STEP_LIMIT,
};

struct PpuStop {
    PpuStopReason reason = PPU_STOP_STEP_LIMIT;
    uint32_t pc = 0;
    uint32_t target = 0;
    uint64_t steps = 0;
    uint32_t raw = 0;
    PpuInsn insn;
};

/* Run from start_pc until blr returns to return_lr, a syscall/trap, an
 * unsupported instruction, a memory fault, or max_steps. `return_lr` is
 * normally 0 for a top-level test harness. LR is left as the caller set it
 * (callers resuming after a syscall keep the saved LR). */
void ppu_interp_run(PpuState* state, const PpuMemory* mem, uint32_t start_pc,
                    uint32_t return_lr, uint64_t max_steps, PpuStop* stop);

/* Built-in smoke tests for decoder + interpreter semantics. Returns true on
 * success; on failure writes a short reason to err. */
bool ppu_interp_selftest(char* err, size_t err_size);

#endif
