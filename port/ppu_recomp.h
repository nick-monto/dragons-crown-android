/*
 * Compatibility declarations for the ps3recomp PPU scaffold.
 *
 * The static PPU lift and its generated ppu_recomp.h are gone: the guest
 * EBOOT is decoded and translated at runtime by ppu_jit.cpp/ppu_interp.cpp.
 * The toolkit scaffold files (ppu_loader, ppu_hle, ppu_fs, ppu_sysprx) still
 * include "ppu_recomp.h" for the shared ppu_context layout and VM helpers, so
 * this header supplies that small interface and an empty lifted function
 * table.
 */
#ifndef DCP3_PPU_RECOMP_H
#define DCP3_PPU_RECOMP_H

#include "ppu_context.h"

#ifdef __cplusplus
extern "C" {
#endif

extern uint8_t* vm_base;
extern uint32_t ppu_vm_size;

uint8_t  vm_read8 (uint64_t addr);
uint16_t vm_read16(uint64_t addr);
uint32_t vm_read32(uint64_t addr);
uint64_t vm_read64(uint64_t addr);
void     vm_write8 (uint64_t addr, uint8_t  val);
void     vm_write16(uint64_t addr, uint16_t val);
void     vm_write32(uint64_t addr, uint32_t val);
void     vm_write64(uint64_t addr, uint64_t val);

int ppu_stwcx32(uint64_t addr, uint32_t expected, uint32_t val);
int ppu_stdcx64(uint64_t addr, uint64_t expected, uint64_t val);

void lv2_syscall(ppu_context* ctx);

typedef struct {
    uint64_t addr;
    void (*func)(ppu_context*);
    const char* name;
} func_entry;

extern const func_entry function_table[];
extern const uint64_t function_table_count;

#ifdef __cplusplus
}
#endif

#endif /* DCP3_PPU_RECOMP_H */
