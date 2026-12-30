/* Generic PowerPC64 (Cell PPU) instruction decoder for the on-device
 * interpreter. This is the first slice: integer, branch, load/store, CR/SPR
 * and scalar floating-point instructions used by ordinary PPU code. Unknown
 * encodings decode to PPU_OP_UNKNOWN rather than a guessed instruction. */
#ifndef DCP3_PPU_DECODE_H
#define DCP3_PPU_DECODE_H

#include <stdint.h>

enum PpuOp : uint16_t {
    PPU_OP_UNKNOWN = 0,
    PPU_OP_B, PPU_OP_BC, PPU_OP_BCLR, PPU_OP_BCCTR, PPU_OP_SC,
    PPU_OP_CRAND, PPU_OP_CROR, PPU_OP_CRXOR, PPU_OP_CRNOR,
    PPU_OP_CRNAND, PPU_OP_CREQV, PPU_OP_CRANDC, PPU_OP_CRORC,
    PPU_OP_MCRF, PPU_OP_SYNC, PPU_OP_ISYNC,
    PPU_OP_DCBT, PPU_OP_DCBTST, PPU_OP_DCBA, PPU_OP_DCBF, PPU_OP_DCBST, PPU_OP_ICBI,
    PPU_OP_DCBZ,
    PPU_OP_ADDI, PPU_OP_ADDIS, PPU_OP_ADDIC, PPU_OP_ADDIC_DOT,
    PPU_OP_SUBFIC, PPU_OP_MULLI,
    PPU_OP_ORI, PPU_OP_ORIS, PPU_OP_XORI, PPU_OP_XORIS,
    PPU_OP_ANDI_DOT, PPU_OP_ANDIS_DOT,
    PPU_OP_CMP, PPU_OP_CMPL, PPU_OP_CMPI, PPU_OP_CMPLI,
    PPU_OP_ADD, PPU_OP_ADDC, PPU_OP_ADDE, PPU_OP_ADDME, PPU_OP_ADDZE,
    PPU_OP_SUBF, PPU_OP_SUBFC, PPU_OP_SUBFE, PPU_OP_SUBFME, PPU_OP_SUBFZE,
    PPU_OP_NEG, PPU_OP_MULLW, PPU_OP_MULLD, PPU_OP_MULHW, PPU_OP_MULHWU,
    PPU_OP_MULHD, PPU_OP_MULHDU, PPU_OP_DIVW, PPU_OP_DIVWU, PPU_OP_DIVD, PPU_OP_DIVDU,
    PPU_OP_AND, PPU_OP_OR, PPU_OP_XOR, PPU_OP_NAND, PPU_OP_NOR,
    PPU_OP_EQV, PPU_OP_ANDC, PPU_OP_ORC,
    PPU_OP_EXTSB, PPU_OP_EXTSH, PPU_OP_EXTSW, PPU_OP_CNTLZW, PPU_OP_CNTLZD,
    PPU_OP_SLW, PPU_OP_SRW, PPU_OP_SRAW, PPU_OP_SRAWI,
    PPU_OP_SLD, PPU_OP_SRD, PPU_OP_SRAD, PPU_OP_SRADI,
    PPU_OP_RLWINM, PPU_OP_RLWIMI, PPU_OP_RLWNM,
    PPU_OP_RLDICL, PPU_OP_RLDICR, PPU_OP_RLDIC, PPU_OP_RLDIMI,
    PPU_OP_RLDCL, PPU_OP_RLDCR,
    PPU_OP_LBZ, PPU_OP_LBZU, PPU_OP_LBZX, PPU_OP_LBZUX,
    PPU_OP_LHZ, PPU_OP_LHZU, PPU_OP_LHZX, PPU_OP_LHZUX,
    PPU_OP_LHA, PPU_OP_LHAU, PPU_OP_LHAX, PPU_OP_LHAUX,
    PPU_OP_LWZ, PPU_OP_LWZU, PPU_OP_LWZX, PPU_OP_LWZUX,
    PPU_OP_LWA, PPU_OP_LWAX, PPU_OP_LWAUX,
    PPU_OP_LD, PPU_OP_LDU, PPU_OP_LDX, PPU_OP_LDUX,
    PPU_OP_LWBRX, PPU_OP_LHBRX, PPU_OP_LDBRX,
    PPU_OP_STB, PPU_OP_STBU, PPU_OP_STBX, PPU_OP_STBUX,
    PPU_OP_STH, PPU_OP_STHU, PPU_OP_STHX, PPU_OP_STHUX,
    PPU_OP_STW, PPU_OP_STWU, PPU_OP_STWX, PPU_OP_STWUX,
    PPU_OP_STD, PPU_OP_STDU, PPU_OP_STDX, PPU_OP_STDUX,
    PPU_OP_STWBRX, PPU_OP_STHBRX, PPU_OP_STDBRX,
    PPU_OP_LWARX, PPU_OP_LDARX, PPU_OP_STWCX, PPU_OP_STDCX,
    PPU_OP_LFS, PPU_OP_LFSU, PPU_OP_LFSX, PPU_OP_LFSUX,
    PPU_OP_LFD, PPU_OP_LFDU, PPU_OP_LFDX, PPU_OP_LFDUX,
    PPU_OP_STFS, PPU_OP_STFSU, PPU_OP_STFSX, PPU_OP_STFSUX, PPU_OP_STFIWX,
    PPU_OP_STFD, PPU_OP_STFDU, PPU_OP_STFDX, PPU_OP_STFDUX,
    PPU_OP_MFSPR, PPU_OP_MTSPR, PPU_OP_MFCR, PPU_OP_MTCRF,
    PPU_OP_FADD, PPU_OP_FSUB, PPU_OP_FMUL, PPU_OP_FDIV,
    PPU_OP_FMADD, PPU_OP_FMSUB, PPU_OP_FNMADD, PPU_OP_FNMSUB,
    PPU_OP_FADD_S, PPU_OP_FSUB_S, PPU_OP_FMUL_S, PPU_OP_FDIV_S,
    PPU_OP_FMADD_S, PPU_OP_FMSUB_S, PPU_OP_FNMADD_S, PPU_OP_FNMSUB_S,
    PPU_OP_FSQRT, PPU_OP_FSQRT_S, PPU_OP_FRSP, PPU_OP_FMR,
    PPU_OP_FNEG, PPU_OP_FABS, PPU_OP_FNABS,
    PPU_OP_FCTIW, PPU_OP_FCTIWZ, PPU_OP_FCTID, PPU_OP_FCTIDZ, PPU_OP_FCFID,
    PPU_OP_FCMPU, PPU_OP_FCMPO, PPU_OP_FSEL,
    PPU_OP_VMX,
};

struct PpuInsn {
    uint32_t raw = 0;
    uint32_t addr = 0;
    PpuOp op = PPU_OP_UNKNOWN;
    uint8_t rd = 0;       /* RT/RS/frD */
    uint8_t ra = 0;       /* RA/frA */
    uint8_t rb = 0;       /* RB/frB */
    uint8_t frc = 0;      /* frC (bits 21-25) */
    uint8_t bo = 0;
    uint8_t bi = 0;
    uint8_t bf = 0;
    uint8_t l_bit = 0;
    uint8_t sh = 0;
    uint8_t mb = 0;
    uint8_t me = 0;
    uint8_t cr_bt = 0, cr_ba = 0, cr_bb = 0;
    uint8_t crm = 0;
    int32_t simm = 0;
    uint32_t imm = 0;
    uint32_t target = 0;
    uint32_t spr = 0;
    bool aa = false;
    bool lk = false;
    bool rc_bit = false;
    bool oe = false;
};

bool ppu_decode(uint32_t raw, uint32_t addr, PpuInsn* out);
const char* ppu_op_name(PpuOp op);

#endif
