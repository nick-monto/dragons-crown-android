/* AltiVec/VMX execution for the generic PPU interpreter. Uses the toolkit's
 * exact ppu_vmx.h scalar/vector helpers and adds the byte-order-sensitive
 * vector load/store/permute/merge/splat operations. */
#ifndef DCP3_PPU_VMX_EXEC_H
#define DCP3_PPU_VMX_EXEC_H

#include "ppu_interp.h"

bool ppu_vmx_exec(PpuState* s, const PpuMemory* mem, const PpuInsn& in, bool* fault);

#endif
